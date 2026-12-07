#pragma once

#include <cstddef>
#include <cstdint>
#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <narval/loader/elf_file.h>
#include <narval/memory/guest_memory.h>
#include <vector>

namespace narval {

enum class SectionLoadSource {
    FileBytes,
    ZeroFill,
};

struct SectionPlacement {
    std::size_t section_index = 0;
    std::string name;
    GuestPtr address;
    std::size_t size = 0;
    std::size_t alignment = 1;
    MemoryPermission permissions = MemoryPermission::Read;
    SectionLoadSource source = SectionLoadSource::FileBytes;
};

struct MemoryLayoutPlan {
    GuestPtr base;
    std::size_t span_size = 0;
    std::vector<SectionPlacement> placements;

    GuestPtr end_address() const;
};

class MemoryLayoutPlanner {
public:
    static Result<MemoryLayoutPlan> plan(
        const ElfFile& elf,
        GuestPtr base,
        std::size_t minimum_section_start_alignment = 1);
};

const char* to_string(SectionLoadSource source);

} // namespace narval
