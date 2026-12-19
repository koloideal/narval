#pragma once

#include <cstdint>
#include <memory>
#include <narval/api/api_catalog.h>
#include <narval/api/api_dispatcher.h>
#include <narval/application/fap_image_loader.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>
#include <narval/memory/handle_table.h>
#include <functional>
#include <optional>
#include <vector>

namespace narval {

class VirtualFilesystem;

// Loader-side plugin (.fal) support. Flipper plugins are the same relocatable
// ELF objects as applications; the host app drives the load itself through
// flipper_application_* calls: alloc object, preload file bytes, map sections
// into memory, then either run the entry on a thread or — for plugins — read
// the plugin descriptor and call its entry point directly as a function.
// Because guest code invocation is natural here, no thread emulation is needed
// for the descriptor pattern: after map_to_memory the plugin code simply sits
// in guest memory and the host's calls flow into it.
//
// Descriptor discovery follows the firmware mechanism exactly: the ELF entry
// point is a two-instruction stub `ldr r0, [pc]; bx lr` whose embedded literal
// word is relocated at load time to the runtime address of the
// FlipperAppPluginDescriptor struct. Reading the relocated word back out of
// guest memory yields the descriptor pointer — the relocations that fix up
// the descriptor fields are the loader's ordinary R_ARM_ABS32 pipeline.
class PluginService {
public:
    PluginService(HandleTable& handles, GuestMemory& memory, const ApiCatalog& catalog, ApiDispatcher& dispatcher);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

    // Variable materialization for plugin images reuses the main image's
    // populators; the host supplies one closure because notification backing
    // needs heap access this service does not have.
    void set_variable_populator(std::function<void(const LoadedFapImage&)> populator);
    void set_vfs(const VirtualFilesystem* vfs);

private:
    struct PluginObject {
        std::vector<std::uint8_t> bytes;
        FapManifest manifest;
        bool preloaded = false;
        bool mapped = false;
        std::optional<LoadedFapImage> image;
        std::uint32_t window_index = 0;
    };

    Result<void> alloc(ApiInvocation& invocation);
    Result<void> free_object(ApiInvocation& invocation);
    Result<void> preload(ApiInvocation& invocation);
    Result<void> preload_manifest(ApiInvocation& invocation);
    Result<void> get_manifest(ApiInvocation& invocation);
    Result<void> map_to_memory(ApiInvocation& invocation);
    Result<void> load(ApiInvocation& invocation);
    Result<void> is_plugin(ApiInvocation& invocation);
    Result<void> plugin_get_descriptor(ApiInvocation& invocation);
    Result<void> load_name_and_icon(ApiInvocation& invocation);

    // Composite api resolver (lib/flipper_application/plugins/composite_resolver.c):
    // a chain of hash tables harvested from loaded plugins' HashtableApiInterface
    // structs. Firmware chains resolver callbacks — guest code inside each
    // plugin — but every shipped table is a sorted {hash, address} array in
    // guest memory, so the host parses tables directly at add time and never
    // executes guest code for resolution.
    struct CompositeResolverObject {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> symbols;
    };

    // Plugin manager (plugin_manager.c): the composition apps like metroflip,
    // js_app, the system nfc/subghz actually use — alloc with an appid filter
    // and a resolver, load .fal files, validate descriptor appid/version,
    // hand descriptors and entry points back by index.
    struct PluginManagerObject {
        std::string appid;
        std::uint32_t api_version = 0;
        std::uint32_t resolver_handle = 0;
        // Single-interface case: the app passed a raw hashtable interface
        // rather than a composite — captured at alloc time.
        std::vector<std::pair<std::uint32_t, std::uint32_t>> direct_symbols;
        struct Entry {
            FapManifest manifest;
            std::optional<LoadedFapImage> image;
            std::uint32_t descriptor = 0;
            std::uint32_t window_index = 0;
        };
        std::vector<Entry> loaded;
    };

    Result<void> composite_resolver_alloc(ApiInvocation& invocation);
    Result<void> composite_resolver_free(ApiInvocation& invocation);
    Result<void> composite_resolver_get(ApiInvocation& invocation);
    Result<void> composite_resolver_add(ApiInvocation& invocation);
    Result<void> manager_alloc(ApiInvocation& invocation);
    Result<void> manager_free(ApiInvocation& invocation);
    Result<void> manager_load_single(ApiInvocation& invocation);
    Result<void> manager_load_all(ApiInvocation& invocation);
    Result<void> manager_get_count(ApiInvocation& invocation);
    Result<void> manager_get(ApiInvocation& invocation);
    Result<void> manager_get_ep(ApiInvocation& invocation);

    // Reads a HashtableApiInterface from guest memory: elf header (u16 major
    // @0, u16 minor @2, resolver callback @4) then table_cbegin @8 / table_cend
    // @12; entries are sorted {hash u32, address u32} pairs. Returns false
    // when the shape is implausible — zero pointers, inverted range, or a
    // table spanning megabytes are not a hashtable interface.
    bool harvest_hashtable(
        std::uint32_t interface_ptr,
        std::vector<std::pair<std::uint32_t, std::uint32_t>>& out);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> collect_chain_symbols(const PluginManagerObject& manager);
    std::uint32_t read_descriptor_entry_field(std::uint32_t descriptor, std::uint32_t offset);

    Result<void> preload_impl(ApiInvocation& invocation, PluginObject& object);
    Result<std::uint32_t> map_impl(PluginObject& object);
    Result<std::uint32_t> map_impl(
        PluginObject& object,
        const std::vector<std::pair<std::uint32_t, std::uint32_t>>& extra_symbols);

    HandleTable* handles_;
    GuestMemory* memory_;
    const ApiCatalog* catalog_;
    ApiDispatcher* dispatcher_;
    std::function<void(const LoadedFapImage&)> populator_;
    const VirtualFilesystem* vfs_ = nullptr;

    // Plugin images land in fixed windows above the main image: sections at
    // 0x11000000+ (the main app window has 16MB before colliding), thunks and
    // variable backing in parallel high windows of the same neighborhoods the
    // main image uses.
    std::uint32_t next_window_index_ = 0;
};

} // namespace narval
