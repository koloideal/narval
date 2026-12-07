#pragma once

#include <narval/domain/error.h>
#include <narval/loader/elf_file.h>
#include <narval/loader/memory_layout.h>
#include <narval/memory/guest_memory.h>

namespace narval {

class SectionLoader {
public:
    static Result<void> load(
        const ElfFile& elf,
        const MemoryLayoutPlan& layout,
        GuestMemory& memory);

    static Result<void> protect(
        const MemoryLayoutPlan& layout,
        GuestMemory& memory);
};

} // namespace narval
