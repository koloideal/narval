#include <narval/loader/relocation_plan.h>

#include <narval/domain/binary_reader.h>

namespace narval {
namespace {

Error relocation_error(std::string message) {
    return Error::make(ErrorCode::InvalidFormat, "relocations: " + std::move(message));
}

} // namespace

std::size_t RelocationPlan::unsupported_count() const {
    std::size_t count = 0;
    for(const auto& entry : entries) {
        if(!entry.supported) ++count;
    }
    return count;
}

std::size_t RelocationPlan::error_count() const {
    std::size_t count = 0;
    for(const auto& diagnostic : diagnostics) {
        if(diagnostic.severity == RelocationDiagnosticSeverity::Error) ++count;
    }
    return count;
}

Result<RelocationPlan> RelocationPlanner::build(const ElfFile& elf) {
    RelocationPlan plan;

    if(elf.has_fast_relocations()) {
        plan.diagnostics.push_back(RelocationDiagnostic{
            RelocationDiagnosticSeverity::Info,
            "fast relocation sections are present; standard relocation sections are still authoritative in this stage",
            ".fast.rel.*",
            std::nullopt,
        });
    }

    for(const auto& relocation_info : elf.relocation_sections()) {
        if(relocation_info.index >= elf.sections().size()) {
            return Result<RelocationPlan>::failure(relocation_error("relocation section index is out of range"));
        }
        if(relocation_info.target_section_index >= elf.sections().size()) {
            plan.diagnostics.push_back(RelocationDiagnostic{
                RelocationDiagnosticSeverity::Error,
                "target section index is out of range",
                relocation_info.name,
                std::nullopt,
            });
            continue;
        }

        const ElfSection& section = elf.sections()[relocation_info.index];
        auto data_result = elf.section_data(section);
        if(!data_result) {
            return Result<RelocationPlan>::failure(data_result.error());
        }
        const auto data = data_result.value();

        const bool is_rela = relocation_info.kind == RelocationSectionKind::Rela;
        const std::size_t minimum_entry_size = is_rela ? 12u : 8u;
        const std::size_t entry_size = section.entry_size == 0 ? minimum_entry_size : section.entry_size;
        if(entry_size < minimum_entry_size) {
            return Result<RelocationPlan>::failure(relocation_error("relocation entry size is too small"));
        }

        for(std::size_t index = 0; index < relocation_info.relocation_count; ++index) {
            const std::size_t base = index * entry_size;
            auto offset = detail::read_le32(data, base + 0);
            auto info = detail::read_le32(data, base + 4);
            if(!offset || !info) {
                return Result<RelocationPlan>::failure(relocation_error("failed to read relocation entry"));
            }

            std::int32_t addend = 0;
            if(is_rela) {
                auto parsed_addend = detail::read_le32(data, base + 8);
                if(!parsed_addend) {
                    return Result<RelocationPlan>::failure(relocation_error("failed to read RELA addend"));
                }
                addend = static_cast<std::int32_t>(parsed_addend.value());
            }

            const std::uint32_t symbol_index = info.value() >> 8u;
            const std::uint32_t type = info.value() & 0xffu;
            const bool supported = is_supported_arm_relocation(type);

            plan.entries.push_back(RelocationEntry{
                relocation_info.index,
                relocation_info.target_section_index,
                offset.value(),
                symbol_index,
                type,
                is_rela,
                addend,
                supported,
            });

            if(symbol_index >= elf.symbols().size()) {
                plan.diagnostics.push_back(RelocationDiagnostic{
                    RelocationDiagnosticSeverity::Error,
                    "relocation references symbol index out of range",
                    relocation_info.name,
                    offset.value(),
                });
            }
            if(!supported) {
                plan.diagnostics.push_back(RelocationDiagnostic{
                    RelocationDiagnosticSeverity::Error,
                    "unsupported relocation type " + std::to_string(type) + " (" + arm_relocation_name(type) + ")",
                    relocation_info.name,
                    offset.value(),
                });
            }
        }
    }

    return Result<RelocationPlan>::success(std::move(plan));
}

bool is_supported_arm_relocation(std::uint32_t type) {
    switch(type) {
    case 0: // R_ARM_NONE
    case 2: // R_ARM_ABS32
    case 3: // R_ARM_REL32
    case 10: // R_ARM_THM_PC22
    case 28: // R_ARM_CALL
    case 30: // R_ARM_THM_JUMP24
    case 38: // R_ARM_TARGET1
    case 47: // R_ARM_THM_MOVW_ABS_NC
    case 48: // R_ARM_THM_MOVT_ABS
        return true;
    default:
        return false;
    }
}

const char* arm_relocation_name(std::uint32_t type) {
    switch(type) {
    case 0:
        return "R_ARM_NONE";
    case 2:
        return "R_ARM_ABS32";
    case 3:
        return "R_ARM_REL32";
    case 10:
        return "R_ARM_THM_PC22";
    case 28:
        return "R_ARM_CALL";
    case 30:
        return "R_ARM_THM_JUMP24";
    case 38:
        return "R_ARM_TARGET1";
    case 47:
        return "R_ARM_THM_MOVW_ABS_NC";
    case 48:
        return "R_ARM_THM_MOVT_ABS";
    default:
        return "R_ARM_UNKNOWN";
    }
}

const char* to_string(RelocationDiagnosticSeverity severity) {
    switch(severity) {
    case RelocationDiagnosticSeverity::Info:
        return "info";
    case RelocationDiagnosticSeverity::Warning:
        return "warning";
    case RelocationDiagnosticSeverity::Error:
        return "error";
    }
    return "unknown";
}

} // namespace narval
