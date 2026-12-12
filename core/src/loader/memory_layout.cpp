#include <narval/loader/memory_layout.h>

#include <algorithm>

namespace narval {
namespace {

constexpr std::uint32_t shf_write = 0x1;
constexpr std::uint32_t shf_alloc = 0x2;
constexpr std::uint32_t shf_execinstr = 0x4;
constexpr std::uint32_t sht_nobits = 8;

bool is_power_of_two(std::uint32_t value) {
    return value != 0 && (value & (value - 1u)) == 0;
}

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

Error layout_error(std::string message) {
    return Error::make(ErrorCode::InvalidFormat, "memory layout: " + std::move(message));
}

} // namespace

GuestPtr MemoryLayoutPlan::end_address() const {
    return GuestPtr{base.value + static_cast<std::uint32_t>(span_size)};
}

Result<MemoryLayoutPlan> MemoryLayoutPlanner::plan(
    const ElfFile& elf,
    GuestPtr base,
    std::size_t minimum_section_start_alignment) {
    MemoryLayoutPlan plan;
    plan.base = base;

    std::uint64_t cursor = base.value;
    const std::uint64_t start = cursor;

    for(const auto& section : elf.sections()) {
        if((section.flags & shf_alloc) == 0 || section.size == 0) {
            continue;
        }

        const std::uint32_t section_alignment = section.alignment == 0 ? 1 : section.alignment;
        const std::size_t alignment = static_cast<std::size_t>(
            std::max<std::uint64_t>(section_alignment, minimum_section_start_alignment));
        if(!is_power_of_two(static_cast<std::uint32_t>(alignment))) {
            return Result<MemoryLayoutPlan>::failure(layout_error(
                "section '" + section.name + "' has non-power-of-two alignment " + std::to_string(alignment)));
        }

        cursor = align_up(cursor, alignment);
        if(cursor > 0xffffffffull || cursor + section.size > 0x100000000ull) {
            return Result<MemoryLayoutPlan>::failure(Error::make(
                ErrorCode::OutOfBounds,
                "memory layout: section '" + section.name + "' crosses guest address space end"));
        }

        MemoryPermission permissions = MemoryPermission::Read;
        if((section.flags & shf_write) != 0) {
            permissions = permissions | MemoryPermission::Write;
        }
        if((section.flags & shf_execinstr) != 0) {
            permissions = permissions | MemoryPermission::Execute;
        } else {
            // On device the whole fap image lives in RAM and the loader does
            // not MPU-protect .rodata — firmware-internal apps self-patch
            // descriptor tables stored in nominally-readonly sections.
            permissions = permissions | MemoryPermission::Write;
        }

        plan.placements.push_back(SectionPlacement{
            section.index,
            section.name,
            GuestPtr{static_cast<std::uint32_t>(cursor)},
            section.size,
            static_cast<std::size_t>(alignment),
            permissions,
            section.type == sht_nobits ? SectionLoadSource::ZeroFill : SectionLoadSource::FileBytes,
        });

        cursor += section.size;
    }

    plan.span_size = static_cast<std::size_t>(cursor - start);
    return Result<MemoryLayoutPlan>::success(std::move(plan));
}

const char* to_string(SectionLoadSource source) {
    switch(source) {
    case SectionLoadSource::FileBytes:
        return "file-bytes";
    case SectionLoadSource::ZeroFill:
        return "zero-fill";
    }
    return "unknown";
}

} // namespace narval
