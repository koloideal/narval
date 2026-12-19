#include <cstdio>
#include <cstdlib>
#include <narval/application/fap_image_loader.h>

#include <narval/api/api_import_resolver.h>
#include <narval/loader/relocation_applier.h>
#include <narval/loader/section_loader.h>

namespace narval {
namespace {

void unload_image(GuestMemory& memory, const MemoryLayoutPlan& memory_layout, const ApiImportLayoutPlan& api_layout) {
    for(const auto& placement : memory_layout.placements) {
        (void)memory.unmap(placement.address, placement.size);
    }
    if(api_layout.thunk_span_size != 0) {
        (void)memory.unmap(api_layout.thunk_base, api_layout.thunk_span_size);
    }
    if(api_layout.variable_span_size != 0) {
        (void)memory.unmap(api_layout.variable_base, api_layout.variable_span_size);
    }
}

Result<GuestPtr> find_entry_point(const ElfFile& elf, const MemoryLayoutPlan& layout) {
    for(const auto& placement : layout.placements) {
        if(placement.name == ".text") {
            return Result<GuestPtr>::success(placement.address + elf.entry_offset());
        }
    }
    return Result<GuestPtr>::failure(Error::make(
        ErrorCode::InvalidFormat,
        "FAP load: no loaded .text section for entry point"));
}

} // namespace

Result<LoadedFapImage> FapImageLoader::load(
    std::span<const std::byte> bytes,
    GuestMemory& memory,
    const ApiCatalog& catalog,
    const FapLoadOptions& options) {
    auto package_result = FapPackage::parse(bytes);
    if(!package_result) {
        return Result<LoadedFapImage>::failure(package_result.error());
    }
    FapPackage package = std::move(package_result.value());

    if(options.resolution_mode == ApiResolutionMode::Strict &&
       package.manifest.api_version.major != catalog.profile().major) {
        const bool too_old = package.manifest.api_version.major < catalog.profile().major;
        return Result<LoadedFapImage>::failure(Error::make(
            ErrorCode::Unsupported,
            std::string("FAP load: strict API gate rejected application as ") +
                (too_old ? "too old" : "too new") +
                " (app major " + std::to_string(package.manifest.api_version.major) +
                ", profile major " + std::to_string(catalog.profile().major) + ")"));
    }

    auto layout_result = MemoryLayoutPlanner::plan(package.elf, options.section_base, options.section_start_alignment);
    if(!layout_result) {
        return Result<LoadedFapImage>::failure(layout_result.error());
    }
    MemoryLayoutPlan memory_layout = std::move(layout_result.value());

    auto load_result = SectionLoader::load(package.elf, memory_layout, memory);
    if(!load_result) {
        return Result<LoadedFapImage>::failure(load_result.error());
    }

    if(std::getenv("NARVAL_TRACE_LAYOUT") != nullptr) {
        for(const auto& placement : memory_layout.placements) {
            fprintf(stderr, "[layout] %s @0x%08x size=0x%zx\n",
                placement.name.c_str(), placement.address.value, placement.size);
        }
    }

    auto api_layout_result = ApiImportPlanner::plan(
        package.elf.imports(),
        catalog,
        options.resolution_mode,
        options.api_thunk_base,
        options.api_variable_base,
        options.extra_symbols.empty() ? nullptr : &options.extra_symbols);
    if(!api_layout_result) {
        unload_image(memory, memory_layout, {});
        return Result<LoadedFapImage>::failure(api_layout_result.error());
    }
    ApiImportLayoutPlan api_layout = std::move(api_layout_result.value());

    auto materialize_result = ApiImportMapper::materialize(api_layout, memory);
    if(!materialize_result) {
        unload_image(memory, memory_layout, api_layout);
        return Result<LoadedFapImage>::failure(materialize_result.error());
    }

    auto relocation_plan_result = RelocationPlanner::build(package.elf);
    if(!relocation_plan_result) {
        unload_image(memory, memory_layout, api_layout);
        return Result<LoadedFapImage>::failure(relocation_plan_result.error());
    }
    RelocationPlan relocation_plan = std::move(relocation_plan_result.value());
    if(relocation_plan.error_count() != 0 || relocation_plan.unsupported_count() != 0) {
        unload_image(memory, memory_layout, api_layout);
        return Result<LoadedFapImage>::failure(Error::make(
            ErrorCode::Unsupported,
            "FAP load: relocation plan contains unsupported or invalid entries"));
    }

    ApiImportSymbolResolver external_resolver{api_layout};
    auto relocation_result = RelocationApplier::apply(
        package.elf,
        memory_layout,
        relocation_plan,
        memory,
        external_resolver);
    if(!relocation_result) {
        unload_image(memory, memory_layout, api_layout);
        return Result<LoadedFapImage>::failure(relocation_result.error());
    }

    auto protect_result = SectionLoader::protect(memory_layout, memory);
    if(!protect_result) {
        unload_image(memory, memory_layout, api_layout);
        return Result<LoadedFapImage>::failure(protect_result.error());
    }

    auto entry = find_entry_point(package.elf, memory_layout);
    if(!entry) {
        unload_image(memory, memory_layout, api_layout);
        return Result<LoadedFapImage>::failure(entry.error());
    }

    return Result<LoadedFapImage>::success(LoadedFapImage{
        std::move(package),
        std::move(memory_layout),
        std::move(relocation_plan),
        std::move(api_layout),
        entry.value(),
    });
}


void FapImageLoader::unload(LoadedFapImage& image, GuestMemory& memory) {
    unload_image(memory, image.memory_layout, image.api_import_plan);
}

} // namespace narval
