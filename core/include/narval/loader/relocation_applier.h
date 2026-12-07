#pragma once

#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <narval/loader/elf_file.h>
#include <narval/loader/memory_layout.h>
#include <narval/loader/relocation_plan.h>
#include <narval/memory/guest_memory.h>
#include <string_view>
#include <unordered_map>

namespace narval {

class ExternalSymbolResolver {
public:
    virtual ~ExternalSymbolResolver() = default;
    virtual Result<GuestPtr> resolve_external(const ElfSymbol& symbol) const = 0;
};

class StaticExternalSymbolResolver final : public ExternalSymbolResolver {
public:
    void add(std::string name, GuestPtr address);
    Result<GuestPtr> resolve_external(const ElfSymbol& symbol) const override;

private:
    std::unordered_map<std::string, GuestPtr> addresses_;
};

class RelocationApplier {
public:
    static Result<void> apply(
        const ElfFile& elf,
        const MemoryLayoutPlan& layout,
        const RelocationPlan& plan,
        GuestMemory& memory,
        const ExternalSymbolResolver& external_symbols);
};

} // namespace narval
