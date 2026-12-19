#pragma once

#include <narval/api/api_catalog.h>
#include <narval/api/api_import_layout.h>
#include <narval/domain/error.h>
#include <narval/loader/fap_package.h>
#include <narval/loader/memory_layout.h>
#include <narval/loader/relocation_plan.h>
#include <narval/memory/guest_memory.h>
#include <span>
#include <string>

namespace narval {

struct FapLoadOptions {
    // Appid as the firmware derives it: the fap filename without extension.
    // Drives /assets and /data storage aliasing plus embedded asset extraction.
    // When empty, the lowercased manifest name is the fallback.
    std::string appid;
    GuestPtr section_base{0x10000000};
    GuestPtr api_thunk_base{0x60000000};
    GuestPtr api_variable_base{0x70000000};
    ApiResolutionMode resolution_mode = ApiResolutionMode::Compatibility;
    std::size_t section_start_alignment = 1;
    // Composite-resolver hash→guest-address pairs harvested from previously
    // loaded plugins' api tables, in chain order. Consumed only when the
    // firmware catalog misses — the exact point firmware consults the
    // resolver interface.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> extra_symbols;
};

struct LoadedFapImage {
    FapPackage package;
    MemoryLayoutPlan memory_layout;
    RelocationPlan relocation_plan;
    ApiImportLayoutPlan api_import_plan;
    GuestPtr entry_point;
};

class FapImageLoader {
public:
    static Result<LoadedFapImage> load(
        std::span<const std::byte> bytes,
        GuestMemory& memory,
        const ApiCatalog& catalog,
        const FapLoadOptions& options);
    static void unload(LoadedFapImage& image, GuestMemory& memory);
};

} // namespace narval
