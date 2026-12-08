#include <narval/loader/relocation_plan.h>

#include <narval/domain/binary_reader.h>

#include <unordered_map>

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

    // Fast relocation sections take precedence over standard relocation sections
    // for the same target, mirroring the official Flipper loader.
    std::unordered_map<std::size_t, const FastRelocationSectionInfo*> fast_by_target;
    for(const auto& fast_info : elf.fast_relocation_sections()) {
        const ElfSection* target = elf.find_section(fast_info.target_name);
        if(target == nullptr) {
            plan.diagnostics.push_back(RelocationDiagnostic{
                RelocationDiagnosticSeverity::Error,
                "fast relocation target section '" + fast_info.target_name + "' not found",
                fast_info.name,
                std::nullopt,
            });
            continue;
        }
        fast_by_target[target->index] = &fast_info;
    }

    for(const auto& [target_index, fast_info] : fast_by_target) {
        const ElfSection& fast_section = elf.sections()[fast_info->index];
        auto data_result = elf.section_data(fast_section);
        if(!data_result) {
            return Result<RelocationPlan>::failure(data_result.error());
        }
        const auto data = data_result.value();
        if(data.size() < 5) {
            return Result<RelocationPlan>::failure(relocation_error("fast relocation section is too small"));
        }
        const std::uint8_t version = static_cast<std::uint8_t>(data[0]);
        if(version != 1) {
            return Result<RelocationPlan>::failure(relocation_error(
                "unsupported fast relocation version " + std::to_string(version)));
        }
        auto records_count = detail::read_le32(data, 1);
        if(!records_count) {
            return Result<RelocationPlan>::failure(relocation_error("failed to read fast relocation record count"));
        }

        std::size_t pos = 5;
        for(std::uint32_t record = 0; record < records_count.value(); ++record) {
            if(pos + 5 > data.size()) {
                return Result<RelocationPlan>::failure(relocation_error("fast relocation record header is truncated"));
            }
            const std::uint8_t flags = static_cast<std::uint8_t>(data[pos]);
            const bool is_section = (flags & 0x80u) != 0;
            const std::uint32_t type = flags & 0x7fu;
            pos += 1;
            auto hash_or_section = detail::read_le32(data, pos);
            if(!hash_or_section) {
                return Result<RelocationPlan>::failure(relocation_error("failed to read fast relocation symbol field"));
            }
            pos += 4;

            std::uint32_t section_value = 0;
            if(is_section) {
                if(pos + 4 > data.size()) {
                    return Result<RelocationPlan>::failure(relocation_error("fast relocation section value is truncated"));
                }
                auto parsed_value = detail::read_le32(data, pos);
                if(!parsed_value) {
                    return Result<RelocationPlan>::failure(relocation_error("failed to read fast relocation section value"));
                }
                section_value = parsed_value.value();
                pos += 4;
            }

            if(pos + 4 > data.size()) {
                return Result<RelocationPlan>::failure(relocation_error("fast relocation offset count is truncated"));
            }
            auto offsets_count = detail::read_le32(data, pos);
            if(!offsets_count) {
                return Result<RelocationPlan>::failure(relocation_error("failed to read fast relocation offset count"));
            }
            pos += 4;

            if(pos + static_cast<std::size_t>(offsets_count.value()) * 3u > data.size()) {
                return Result<RelocationPlan>::failure(relocation_error("fast relocation offsets are truncated"));
            }

            const bool supported = is_supported_arm_relocation(type);
            if(!supported) {
                plan.diagnostics.push_back(RelocationDiagnostic{
                    RelocationDiagnosticSeverity::Error,
                    "unsupported fast relocation type " + std::to_string(type) + " (" + arm_relocation_name(type) + ")",
                    fast_info->name,
                    std::nullopt,
                });
            }
            if(is_section && hash_or_section.value() >= elf.sections().size()) {
                plan.diagnostics.push_back(RelocationDiagnostic{
                    RelocationDiagnosticSeverity::Error,
                    "fast relocation references section index out of range",
                    fast_info->name,
                    std::nullopt,
                });
            }

            for(std::uint32_t offset_index = 0; offset_index < offsets_count.value(); ++offset_index) {
                const std::uint32_t offset =
                    static_cast<std::uint32_t>(data[pos]) |
                    (static_cast<std::uint32_t>(data[pos + 1]) << 8u) |
                    (static_cast<std::uint32_t>(data[pos + 2]) << 16u);
                pos += 3;

                RelocationEntry entry;
                entry.relocation_section_index = fast_info->index;
                entry.target_section_index = target_index;
                entry.offset_in_target = offset;
                entry.type = type;
                entry.supported = supported;
                if(is_section) {
                    entry.symbol_kind = RelocationSymbolKind::FastInternalSection;
                    entry.fast_section_index = hash_or_section.value();
                    entry.fast_section_value = section_value;
                } else {
                    entry.symbol_kind = RelocationSymbolKind::FastApiHash;
                    entry.fast_hash = hash_or_section.value();
                }
                plan.entries.push_back(entry);
            }
        }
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

        if(fast_by_target.count(relocation_info.target_section_index) != 0) {
            plan.diagnostics.push_back(RelocationDiagnostic{
                RelocationDiagnosticSeverity::Info,
                "standard relocation section is superseded by fast relocations",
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

            RelocationEntry entry;
            entry.relocation_section_index = relocation_info.index;
            entry.target_section_index = relocation_info.target_section_index;
            entry.offset_in_target = offset.value();
            entry.symbol_index = symbol_index;
            entry.type = type;
            entry.has_explicit_addend = is_rela;
            entry.explicit_addend = addend;
            entry.supported = supported;
            entry.symbol_kind = RelocationSymbolKind::ElfSymbolIndex;
            plan.entries.push_back(entry);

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
    case 42: // R_ARM_TLS_LDO32 — approximated as static offset; see applier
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
    case 42:
        return "R_ARM_TLS_LDO32";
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
