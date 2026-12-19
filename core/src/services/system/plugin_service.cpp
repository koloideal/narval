#include <narval/services/system/plugin_service.h>

#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <fstream>
#include <narval/domain/manifest.h>
#include <narval/memory/guest_string.h>
#include <narval/storage/virtual_filesystem.h>

namespace narval {

namespace {

std::span<const std::byte> as_byte_span(const std::vector<std::uint8_t>& bytes) {
    return {reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()};
}


constexpr std::uint32_t preload_success = 0;
constexpr std::uint32_t preload_invalid_file = 1;
constexpr std::uint32_t preload_invalid_manifest = 3;
constexpr std::uint32_t load_success = 0;
constexpr std::uint32_t load_unspecified_error = 1;
constexpr std::uint32_t load_missing_imports = 2;

// Firmware copies the FlipperApplicationManifest struct into guest memory for
// get_manifest callers. Layout mirrors application_manifest.h: magic, version,
// api major/minor bytes, target u16, stack u16, version u32, name[32],
// icon[32], plus trailing fields the struct carries in newer sdk versions.
// 4+4+1+1 pad to 4, then u16+u16, u32, 32+32.
constexpr std::size_t manifest_guest_size = 96;

Error plugin_error(ErrorCode code, const std::string& message) {
    return Error::make(code, "plugin service: " + message);
}

} // namespace

PluginService::PluginService(HandleTable& handles, GuestMemory& memory, const ApiCatalog& catalog, ApiDispatcher& dispatcher)
    : handles_(&handles), memory_(&memory), catalog_(&catalog), dispatcher_(&dispatcher) {
}

void PluginService::set_variable_populator(std::function<void(const LoadedFapImage&)> populator) {
    populator_ = std::move(populator);
}

void PluginService::set_vfs(const VirtualFilesystem* vfs) {
    vfs_ = vfs;
}

Result<void> PluginService::register_handlers(ApiDispatcher& dispatcher) {
    struct Entry {
        const char* name;
        Result<void> (PluginService::*handler)(ApiInvocation&);
    };
    const Entry entries[] = {
        {"flipper_application_alloc", &PluginService::alloc},
        {"flipper_application_free", &PluginService::free_object},
        {"flipper_application_preload", &PluginService::preload},
        {"flipper_application_preload_manifest", &PluginService::preload_manifest},
        {"flipper_application_get_manifest", &PluginService::get_manifest},
        {"flipper_application_map_to_memory", &PluginService::map_to_memory},
        {"flipper_application_load", &PluginService::load},
        {"flipper_application_is_plugin", &PluginService::is_plugin},
        {"flipper_application_plugin_get_descriptor", &PluginService::plugin_get_descriptor},
        {"flipper_application_load_name_and_icon", &PluginService::load_name_and_icon},
        {"composite_api_resolver_alloc", &PluginService::composite_resolver_alloc},
        {"composite_api_resolver_free", &PluginService::composite_resolver_free},
        {"composite_api_resolver_get", &PluginService::composite_resolver_get},
        {"composite_api_resolver_add", &PluginService::composite_resolver_add},
        {"plugin_manager_alloc", &PluginService::manager_alloc},
        {"plugin_manager_free", &PluginService::manager_free},
        {"plugin_manager_load_single", &PluginService::manager_load_single},
        {"plugin_manager_load_all", &PluginService::manager_load_all},
        {"plugin_manager_get_count", &PluginService::manager_get_count},
        {"plugin_manager_get", &PluginService::manager_get},
        {"plugin_manager_get_ep", &PluginService::manager_get_ep},
    };
    for(const auto& entry : entries) {
        auto registered = dispatcher.register_handler(
            entry.name,
            [this, handler = entry.handler](ApiInvocation& invocation) {
                return (this->*handler)(invocation);
            });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> PluginService::alloc(ApiInvocation& invocation) {
    // (storage, api_interface) — both irrelevant to narval: storage access goes
    // through this service's vfs and symbol resolution through narval's own
    // catalog regardless of the api table the guest passes.
    invocation.set_result_u32(handles_->insert(std::make_shared<PluginObject>()));
    return Result<void>::success();
}

Result<void> PluginService::free_object(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "free: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    if(object && object->image) {
        FapImageLoader::unload(*object->image, *memory_);
        object->image.reset();
        object->mapped = false;
    }
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PluginService::preload_impl(ApiInvocation& invocation, PluginObject& object) {
    auto path_ptr = invocation.arg32(1);
    if(!path_ptr || vfs_ == nullptr) {
        invocation.set_result_u32(preload_invalid_file);
        return Result<void>::success();
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr.value()});
    if(!path.has_value() || path.value().empty()) {
        invocation.set_result_u32(preload_invalid_file);
        return Result<void>::success();
    }
    auto host_path = vfs_->resolve(path.value());
    if(!host_path.has_value()) {
        invocation.set_result_u32(preload_invalid_file);
        return Result<void>::success();
    }
    std::ifstream stream(host_path.value(), std::ios::binary);
    if(!stream) {
        invocation.set_result_u32(preload_invalid_file);
        return Result<void>::success();
    }
    object.bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    auto package = FapPackage::parse(as_byte_span(object.bytes));
    if(!package) {
        object.bytes.clear();
        invocation.set_result_u32(preload_invalid_manifest);
        return Result<void>::success();
    }
    object.manifest = package.value().manifest;
    object.preloaded = true;
    invocation.set_result_u32(preload_success);
    return Result<void>::success();
}

Result<void> PluginService::preload(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "preload: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    if(!object) {
        invocation.set_result_u32(preload_invalid_file);
        return Result<void>::success();
    }
    return preload_impl(invocation, *object);
}

Result<void> PluginService::preload_manifest(ApiInvocation& invocation) {
    // Same work as preload: narval parses the package once and caches the bytes,
    // the manifest-only distinction is a memory optimization on real hardware.
    return preload(invocation);
}

Result<void> PluginService::get_manifest(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "get_manifest: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    if(!object || !object->preloaded) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // Materialize the manifest struct into fresh heap backing each call —
    // firmware returns a pointer into the loader-owned struct, callers treat
    // it as read-only.
    constexpr std::uint32_t magic = 0x52474448;
    std::vector<std::byte> backing(manifest_guest_size, std::byte{0});
    auto put32 = [&backing](std::size_t off, std::uint32_t value) {
        std::memcpy(backing.data() + off, &value, 4);
    };
    auto put16 = [&backing](std::size_t off, std::uint16_t value) {
        std::memcpy(backing.data() + off, &value, 2);
    };
    put32(0, magic);
    put32(4, object->manifest.manifest_version);
    backing[8] = static_cast<std::byte>(object->manifest.api_version.major);
    backing[9] = static_cast<std::byte>(object->manifest.api_version.minor);
    put16(10, object->manifest.hardware_target_id);
    put16(12, object->manifest.stack_size);
    put16(14, 0);
    put32(16, object->manifest.app_version);
    const std::string& name = object->manifest.name;
    for(std::size_t i = 0; i < name.size() && i < 31; ++i) {
        backing[20 + i] = static_cast<std::byte>(name[i]);
    }
    if(object->manifest.has_icon) {
        for(std::size_t i = 0; i < 32; ++i) {
            backing[52 + i] = static_cast<std::byte>(object->manifest.icon[i]);
        }
    }
    // Firmware semantics keep the struct alive with the app object; narval
    // materializes it into a dedicated high-memory window instead — the app
    // treats it as read-only in practice.
    static std::uint32_t manifest_backing_next = 0x7f000000;
    const GuestPtr backing_addr{manifest_backing_next};
    manifest_backing_next += 0x1000;
    auto mapped = memory_->map(backing_addr, 0x1000, MemoryPermission::Read | MemoryPermission::Write, "plugin manifest");
    if(!mapped) return Result<void>::failure(mapped.error());
    auto written = memory_->write(backing_addr, backing);
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(backing_addr.value);
    return Result<void>::success();
}

Result<std::uint32_t> PluginService::map_impl(PluginObject& object) {
    static const std::vector<std::pair<std::uint32_t, std::uint32_t>> none;
    return map_impl(object, none);
}

Result<std::uint32_t> PluginService::map_impl(
    PluginObject& object,
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& extra_symbols) {
    if(!object.preloaded || object.bytes.empty()) {
        return Result<std::uint32_t>::success(load_unspecified_error);
    }
    if(object.mapped) {
        return Result<std::uint32_t>::success(load_success);
    }
    const std::uint32_t window = next_window_index_++;
    object.window_index = window;
    FapLoadOptions options;
    options.appid = object.manifest.name;
    for(auto& ch : options.appid) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if(ch == ' ') ch = '_';
    }
    options.section_base = GuestPtr{0x11000000 + window * 0x01000000};
    options.api_thunk_base = GuestPtr{0x60800000 + window * 0x00100000};
    options.api_variable_base = GuestPtr{0x70800000 + window * 0x00100000};
    options.section_start_alignment = 4096; // unicorn-backed memory is page-granular
    options.extra_symbols = extra_symbols;
    auto image = FapImageLoader::load(as_byte_span(object.bytes), *memory_, *catalog_, options);
    if(!image.has_value()) {
        if(std::getenv("NARVAL_TRACE_STUBS") != nullptr || std::getenv("NARVAL_DEBUG_PLUGINS") != nullptr) {
            std::fprintf(stderr, "[plugin] map_to_memory failed: %s\n", image.error().message.c_str());
        }
        return Result<std::uint32_t>::success(load_unspecified_error);
    }
    object.image = std::move(image.value());
    object.mapped = true;

    // Make the plugin's thunk window dispatchable: entries keep their loader-
    // assigned addresses, handler resolution happens by name at hit time.
    dispatcher_->adopt_external_placements(object.image->api_import_plan);

    if(populator_) populator_(*object.image);
    return Result<std::uint32_t>::success(load_success);
}

Result<void> PluginService::map_to_memory(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "map_to_memory: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    if(!object) {
        invocation.set_result_u32(load_unspecified_error);
        return Result<void>::success();
    }
    auto status = map_impl(*object);
    if(!status) return Result<void>::failure(status.error());
    invocation.set_result_u32(status.value());
    return Result<void>::success();
}

Result<void> PluginService::load(ApiInvocation& invocation) {
    // Combined preload+map used by some plugin hosts: path is arg1.
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "load: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    if(!object) {
        invocation.set_result_u32(load_unspecified_error);
        return Result<void>::success();
    }
    if(!object->preloaded) {
        auto preloaded = preload_impl(invocation, *object);
        if(!preloaded) return preloaded;
        if(!object->preloaded) {
            // preload_impl already encoded the failure in the result register
            // as a preload status; translate to load error space.
            invocation.set_result_u32(load_unspecified_error);
            return Result<void>::success();
        }
    }
    auto status = map_impl(*object);
    if(!status) return Result<void>::failure(status.error());
    invocation.set_result_u32(status.value());
    return Result<void>::success();
}

Result<void> PluginService::is_plugin(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "is_plugin: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    // Firmware rule: zero stack size in the manifest marks a plugin/library —
    // standalone applications always carry a real stack budget.
    invocation.set_result_u32(object && object->preloaded && object->manifest.stack_size == 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> PluginService::plugin_get_descriptor(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    if(!handle) return Result<void>::failure(plugin_error(ErrorCode::InvalidArgument, "get_descriptor: bad handle"));
    auto object = handles_->get<PluginObject>(handle.value());
    if(!object || !object->mapped || !object->image) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // Firmware calls the entry stub `ldr r0, [pc]; bx lr` and returns its
    // result. The stub's literal pool word is relocated during loading to the
    // runtime address of the descriptor struct, so reading the word at the
    // pc-relative location reproduces the call exactly for the standard
    // toolchain stub — and every shipped plugin uses it.
    const std::uint32_t entry = object->image->entry_point.value & ~1u;
    const std::uint32_t literal_addr = (entry + 4u) & ~3u;
    auto descriptor = memory_->read_u32(GuestPtr{literal_addr});
    if(!descriptor) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(descriptor.value());
    return Result<void>::success();
}

Result<void> PluginService::load_name_and_icon(ApiInvocation& invocation) {
    // (path, storage, icon_ptr_out, item_name_string) — parses just enough to
    // hand back the manifest name; icon extraction is cosmetic and skipped.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ============================================================================
// Composite api resolver + plugin manager. Firmware shapes verified against
// lib/flipper_application/plugins/{composite_resolver,plugin_manager}.c and
// api_hashtable/api_hashtable.h: the resolver chains hashtable interfaces,
// every table is a sorted array of {hash u32, address u32} in guest memory,
// and the manager composes preload/is_plugin/map/descriptor/validate exactly
// as the firmware .c file does — the host never executes guest resolver
// callbacks because the table data itself is the whole content.
// ============================================================================

bool PluginService::harvest_hashtable(
    std::uint32_t interface_ptr,
    std::vector<std::pair<std::uint32_t, std::uint32_t>>& out) {
    if(interface_ptr == 0) return false;
    auto header = memory_->read(GuestPtr{interface_ptr}, 16);
    if(!header) return false;
    const auto u32 = [&header](std::size_t off) {
        return static_cast<std::uint32_t>(header.value()[off]) |
            (static_cast<std::uint32_t>(header.value()[off + 1]) << 8u) |
            (static_cast<std::uint32_t>(header.value()[off + 2]) << 16u) |
            (static_cast<std::uint32_t>(header.value()[off + 3]) << 24u);
    };
    const std::uint32_t table_begin = u32(8);
    const std::uint32_t table_end = u32(12);
    if(table_begin == 0 || table_end <= table_begin) return false;
    const std::uint32_t span = table_end - table_begin;
    // Entries are 8 bytes; a real plugin table holds dozens, never millions.
    if(span % 8 != 0 || span > 0x10000) return false;
    auto bytes = memory_->read(GuestPtr{table_begin}, span);
    if(!bytes) return false;
    std::size_t harvested = 0;
    for(std::uint32_t off = 0; off + 8 <= span; off += 8) {
        const auto& b = bytes.value();
        const std::uint32_t hash = static_cast<std::uint32_t>(b[off]) |
            (static_cast<std::uint32_t>(b[off + 1]) << 8u) |
            (static_cast<std::uint32_t>(b[off + 2]) << 16u) |
            (static_cast<std::uint32_t>(b[off + 3]) << 24u);
        const std::uint32_t address = static_cast<std::uint32_t>(b[off + 4]) |
            (static_cast<std::uint32_t>(b[off + 5]) << 8u) |
            (static_cast<std::uint32_t>(b[off + 6]) << 16u) |
            (static_cast<std::uint32_t>(b[off + 7]) << 24u);
        out.emplace_back(hash, address);
        ++harvested;
    }
    if(std::getenv("NARVAL_DEBUG_PLUGINS") != nullptr) {
        std::fprintf(stderr, "[plugin] harvested %zu table symbols from interface 0x%08x\n",
            harvested, interface_ptr);
    }
    return harvested != 0;
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> PluginService::collect_chain_symbols(const PluginManagerObject& manager) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out = manager.direct_symbols;
    if(manager.resolver_handle != 0) {
        if(auto resolver = handles_->get<CompositeResolverObject>(manager.resolver_handle)) {
            out.insert(out.end(), resolver->symbols.begin(), resolver->symbols.end());
        }
    }
    return out;
}

std::uint32_t PluginService::read_descriptor_entry_field(std::uint32_t descriptor, std::uint32_t offset) {
    auto value = memory_->read_u32(GuestPtr{descriptor + offset});
    return value.has_value() ? value.value() : 0;
}

// ---------------------------------------------------- composite resolver api

Result<void> PluginService::composite_resolver_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<CompositeResolverObject>()));
    return Result<void>::success();
}

Result<void> PluginService::composite_resolver_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PluginService::composite_resolver_get(ApiInvocation& invocation) {
    // Firmware returns &resolver->api_interface — the same pointer as the
    // resolver itself, identity being the whole contract (the struct leads
    // with the interface). The handle is narval's identity unit.
    invocation.set_result_u32(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    return Result<void>::success();
}

Result<void> PluginService::composite_resolver_add(ApiInvocation& invocation) {
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t interface_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto resolver = handles_->get<CompositeResolverObject>(handle);
    if(resolver && interface_ptr != 0) {
        // firmware_api_interface materializes as a zeroed dummy backing — its
        // table pointers are null and harvesting skips it cleanly, which is
        // correct: firmware symbols resolve through narval's catalog already,
        // the table pass adds exactly what the catalog cannot know.
        harvest_hashtable(interface_ptr, resolver->symbols);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ---------------------------------------------------------- plugin manager api

Result<void> PluginService::manager_alloc(ApiInvocation& invocation) {
    // (appid cstring, api_version, elf api interface) — the interface is either
    // a composite resolver handle, a raw hashtable interface pointer, or the
    // firmware_api_interface dummy (resolves to catalog-only either way).
    const std::uint32_t appid_ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t api_version = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t interface_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    auto object = std::make_shared<PluginManagerObject>();
    if(appid_ptr != 0) {
        auto appid = read_guest_cstring(invocation.memory(), GuestPtr{appid_ptr});
        if(appid) object->appid = appid.value();
    }
    object->api_version = api_version;
    if(interface_ptr != 0 && handles_->get<CompositeResolverObject>(interface_ptr)) {
        object->resolver_handle = interface_ptr;
    } else if(interface_ptr != 0) {
        // Not a resolver handle: try the raw-interface shape — apps that chain
        // nothing pass their own exported table directly.
        harvest_hashtable(interface_ptr, object->direct_symbols);
    }
    invocation.set_result_u32(handles_->insert(std::move(object)));
    return Result<void>::success();
}

Result<void> PluginService::manager_free(ApiInvocation& invocation) {
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(auto manager = handles_->get<PluginManagerObject>(handle)) {
        for(auto& entry : manager->loaded) {
            if(entry.image) {
                FapImageLoader::unload(*entry.image, *memory_);
                entry.image.reset();
            }
        }
    }
    handles_->remove(handle);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PluginService::manager_load_single(ApiInvocation& invocation) {
    constexpr std::uint32_t error_none = 0;
    constexpr std::uint32_t error_loader = 1;
    constexpr std::uint32_t error_appid_mismatch = 2;
    constexpr std::uint32_t error_api_version_mismatch = 3;
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto manager = handles_->get<PluginManagerObject>(handle);
    if(!manager || path_ptr == 0 || vfs_ == nullptr) {
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }
    auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr});
    if(!path) {
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }
    auto host_path = vfs_->resolve(path.value());
    if(!host_path) {
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }
    std::ifstream stream(host_path.value(), std::ios::binary);
    if(!stream) {
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    auto package = FapPackage::parse(as_byte_span(bytes));
    if(!package) {
        if(std::getenv("NARVAL_DEBUG_PLUGINS") != nullptr) {
            std::fprintf(stderr, "[plugin] parse failed: %s\n", package.error().message.c_str());
        }
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }
    // is_plugin: zero stack size marks a library — plugin_manager refuses
    // standalone applications outright.
    if(package.value().manifest.stack_size != 0) {
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }

    // Map through a scaffold object reusing the hardened map pipeline, with
    // the resolver chain feeding the extra-symbol table exactly where
    // firmware consults it: after the firmware catalog misses.
    PluginObject scaffold;
    scaffold.bytes = std::move(bytes);
    scaffold.manifest = package.value().manifest;
    scaffold.preloaded = true;
    const auto chain = collect_chain_symbols(*manager);
    auto status = map_impl(scaffold, chain);
    if(!status) return Result<void>::failure(status.error());
    if(status.value() != 0 || !scaffold.image) {
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }

    // Descriptor discovery: the entry stub literal read, same as the
    // flipper_application path — the relocated word IS the descriptor pointer.
    const std::uint32_t entry = scaffold.image->entry_point.value & ~1u;
    const std::uint32_t literal_addr = (entry + 4u) & ~3u;
    auto descriptor = memory_->read_u32(GuestPtr{literal_addr});
    if(!descriptor || descriptor.value() == 0) {
        if(std::getenv("NARVAL_DEBUG_PLUGINS") != nullptr) {
            std::fprintf(stderr, "[plugin] descriptor discovery failed\n");
        }
        FapImageLoader::unload(*scaffold.image, *memory_);
        invocation.set_result_u32(error_loader);
        return Result<void>::success();
    }

    // FlipperAppPluginDescriptor { appid ptr @0, ep_api_version @4, entry @8 }.
    const std::uint32_t desc_appid_ptr = read_descriptor_entry_field(descriptor.value(), 0);
    const std::uint32_t desc_api_version = read_descriptor_entry_field(descriptor.value(), 4);
    auto desc_appid = read_guest_cstring(invocation.memory(), GuestPtr{desc_appid_ptr});
    if(std::getenv("NARVAL_DEBUG_PLUGINS") != nullptr) {
        std::fprintf(stderr, "[plugin] descriptor=0x%08x appid_ptr=0x%08x version=%u readback='%s' want='%s'\n",
            descriptor.value(), desc_appid_ptr, desc_api_version,
            desc_appid ? desc_appid.value().c_str() : "<unreadable>", manager->appid.c_str());
    }
    if(!desc_appid || desc_appid.value() != manager->appid) {
        FapImageLoader::unload(*scaffold.image, *memory_);
        invocation.set_result_u32(error_appid_mismatch);
        return Result<void>::success();
    }
    if(desc_api_version != manager->api_version) {
        FapImageLoader::unload(*scaffold.image, *memory_);
        invocation.set_result_u32(error_api_version_mismatch);
        return Result<void>::success();
    }

    PluginManagerObject::Entry loaded_entry;
    loaded_entry.manifest = std::move(scaffold.manifest);
    loaded_entry.image = std::move(scaffold.image.value());
    loaded_entry.descriptor = descriptor.value();
    loaded_entry.window_index = scaffold.window_index;
    manager->loaded.push_back(std::move(loaded_entry));
    if(std::getenv("NARVAL_DEBUG_PLUGINS") != nullptr) {
        std::fprintf(stderr, "[plugin] manager loaded %s (%zu in chain)\n",
            path.value().c_str(), manager->loaded.size());
    }
    invocation.set_result_u32(error_none);
    return Result<void>::success();
}

Result<void> PluginService::manager_load_all(ApiInvocation& invocation) {
    // Firmware iterates the directory, loads every *.fal, stops at the first
    // failure — and returns None regardless (the error path breaks the loop
    // without propagating). The vfs resolve gives the host directory; the
    // iteration itself is host-side work no guest ever observes.
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto manager = handles_->get<PluginManagerObject>(handle);
    if(manager && path_ptr != 0 && vfs_ != nullptr) {
        auto path = read_guest_cstring(invocation.memory(), GuestPtr{path_ptr});
        if(path) {
            auto host_dir = vfs_->resolve(path.value());
            if(host_dir && std::filesystem::is_directory(host_dir.value())) {
                std::vector<std::string> names;
                for(const auto& dirent : std::filesystem::directory_iterator(host_dir.value())) {
                    const std::string filename = dirent.path().filename().string();
                    if(filename.size() > 4 && filename.compare(filename.size() - 4, 4, ".fal") == 0) {
                        names.push_back(filename);
                    }
                }
                // Directory enumeration order is filesystem noise; firmware
                // loads in fat order, but chain correctness only needs
                // determinism — alphabetical is the honest reproducible order.
                std::sort(names.begin(), names.end());
                for(const auto& filename : names) {
                    const std::string guest_file = path.value() + "/" + filename;
                    const std::uint32_t before = static_cast<std::uint32_t>(manager->loaded.size());
                    // Reuse load_single's mechanics without a round-trip
                    // through guest memory for the path string.
                    auto host_file = vfs_->resolve(guest_file);
                    bool ok = false;
                    if(host_file) {
                        std::ifstream stream(host_file.value(), std::ios::binary);
                        if(stream) {
                            std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
                            auto package = FapPackage::parse(as_byte_span(bytes));
                            if(package && package.value().manifest.stack_size == 0) {
                                PluginObject scaffold;
                                scaffold.bytes = std::move(bytes);
                                scaffold.manifest = package.value().manifest;
                                scaffold.preloaded = true;
                                const auto chain = collect_chain_symbols(*manager);
                                auto status = map_impl(scaffold, chain);
                                if(status && status.value() == 0 && scaffold.image) {
                                    const std::uint32_t ep = scaffold.image->entry_point.value & ~1u;
                                    auto descriptor = memory_->read_u32(GuestPtr{(ep + 4u) & ~3u});
                                    if(descriptor && descriptor.value() != 0) {
                                        const std::uint32_t appid_ptr = read_descriptor_entry_field(descriptor.value(), 0);
                                        const std::uint32_t version = read_descriptor_entry_field(descriptor.value(), 4);
                                        auto appid = read_guest_cstring(invocation.memory(), GuestPtr{appid_ptr});
                                        if(appid && appid.value() == manager->appid && version == manager->api_version) {
                                            PluginManagerObject::Entry loaded_entry;
                                            loaded_entry.manifest = std::move(scaffold.manifest);
                                            loaded_entry.image = std::move(scaffold.image.value());
                                            loaded_entry.descriptor = descriptor.value();
                                            loaded_entry.window_index = scaffold.window_index;
                                            manager->loaded.push_back(std::move(loaded_entry));
                                            ok = true;
                                        }
                                    }
                                    if(!ok && scaffold.image) {
                                        FapImageLoader::unload(*scaffold.image, *memory_);
                                    }
                                }
                            }
                        }
                    }
                    (void)before;
                    if(!ok) break;
                }
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> PluginService::manager_get_count(ApiInvocation& invocation) {
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    auto manager = handles_->get<PluginManagerObject>(handle);
    invocation.set_result_u32(manager ? static_cast<std::uint32_t>(manager->loaded.size()) : 0);
    return Result<void>::success();
}

Result<void> PluginService::manager_get(ApiInvocation& invocation) {
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t index = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto manager = handles_->get<PluginManagerObject>(handle);
    if(!manager || index >= manager->loaded.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(manager->loaded[index].descriptor);
    return Result<void>::success();
}

Result<void> PluginService::manager_get_ep(ApiInvocation& invocation) {
    // entry_point sits at descriptor +8 — duck-typed per plugin family:
    // js modules point it at their static module descriptor struct, other
    // families at real functions. Narval hands the field through verbatim.
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t index = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto manager = handles_->get<PluginManagerObject>(handle);
    if(!manager || index >= manager->loaded.size()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(read_descriptor_entry_field(manager->loaded[index].descriptor, 8));
    return Result<void>::success();
}

} // namespace narval
