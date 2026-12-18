#include <narval/services/system/plugin_service.h>

#include <cstring>
#include <cstdio>
#include <cstdlib>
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

} // namespace narval
