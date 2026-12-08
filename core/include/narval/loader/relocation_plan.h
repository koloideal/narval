#pragma once

#include <cstddef>
#include <cstdint>
#include <narval/domain/error.h>
#include <narval/loader/elf_file.h>
#include <optional>
#include <string>
#include <vector>

namespace narval {

enum class RelocationDiagnosticSeverity {
    Info,
    Warning,
    Error,
};

enum class RelocationSymbolKind {
    ElfSymbolIndex,
    FastInternalSection,
    FastApiHash,
};

struct RelocationEntry {
    std::size_t relocation_section_index = 0;
    std::size_t target_section_index = 0;
    std::uint32_t offset_in_target = 0;
    std::uint32_t type = 0;
    bool has_explicit_addend = false;
    std::int32_t explicit_addend = 0;
    bool supported = false;

    RelocationSymbolKind symbol_kind = RelocationSymbolKind::ElfSymbolIndex;
    std::uint32_t symbol_index = 0;
    std::size_t fast_section_index = 0;
    std::uint32_t fast_section_value = 0;
    std::uint32_t fast_hash = 0;
};

struct RelocationDiagnostic {
    RelocationDiagnosticSeverity severity = RelocationDiagnosticSeverity::Info;
    std::string message;
    std::string section_name;
    std::optional<std::uint32_t> offset;
};

struct RelocationPlan {
    std::vector<RelocationEntry> entries;
    std::vector<RelocationDiagnostic> diagnostics;

    std::size_t unsupported_count() const;
    std::size_t error_count() const;
};

class RelocationPlanner {
public:
    static Result<RelocationPlan> build(const ElfFile& elf);
};

bool is_supported_arm_relocation(std::uint32_t type);
const char* arm_relocation_name(std::uint32_t type);
const char* to_string(RelocationDiagnosticSeverity severity);

} // namespace narval
