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

    Result<void> preload_impl(ApiInvocation& invocation, PluginObject& object);
    Result<std::uint32_t> map_impl(PluginObject& object);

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
