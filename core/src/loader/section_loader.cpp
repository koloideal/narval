#include <narval/loader/section_loader.h>

#include <algorithm>

namespace narval {

Result<void> SectionLoader::load(
    const ElfFile& elf,
    const MemoryLayoutPlan& layout,
    GuestMemory& memory) {
    std::vector<SectionPlacement> mapped;
    mapped.reserve(layout.placements.size());

    auto rollback = [&]() {
        for(auto it = mapped.rbegin(); it != mapped.rend(); ++it) {
            (void)memory.unmap(it->address, it->size);
        }
    };

    for(const auto& placement : layout.placements) {
        if(placement.section_index >= elf.sections().size()) {
            rollback();
            return Result<void>::failure(Error::make(
                ErrorCode::InvalidFormat,
                "section loader: placement section index is out of range"));
        }

        const auto load_permissions = placement.permissions | MemoryPermission::Write;
        auto map_result = memory.map(
            placement.address,
            placement.size,
            load_permissions,
            "fap:" + placement.name);
        if(!map_result) {
            rollback();
            return map_result;
        }
        mapped.push_back(placement);

        if(placement.source == SectionLoadSource::ZeroFill) {
            continue;
        }

        const ElfSection& section = elf.sections()[placement.section_index];
        auto data_result = elf.section_data(section);
        if(!data_result) {
            rollback();
            return Result<void>::failure(data_result.error());
        }
        if(data_result.value().size() != placement.size) {
            rollback();
            return Result<void>::failure(Error::make(
                ErrorCode::InvalidFormat,
                "section loader: file byte count does not match placement size for '" + placement.name + "'"));
        }

        auto write_result = memory.write(placement.address, data_result.value());
        if(!write_result) {
            rollback();
            return write_result;
        }
    }

    return Result<void>::success();
}

Result<void> SectionLoader::protect(
    const MemoryLayoutPlan& layout,
    GuestMemory& memory) {
    for(const auto& placement : layout.placements) {
        auto result = memory.protect(placement.address, placement.size, placement.permissions);
        if(!result) {
            return result;
        }
    }
    return Result<void>::success();
}

} // namespace narval
