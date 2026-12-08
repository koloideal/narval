#pragma once

#include <cstddef>
#include <narval/domain/error.h>
#include <narval/loader/elf_types.h>
#include <optional>
#include <span>
#include <vector>
#include <string_view>

namespace narval {

class ElfFile {
public:
    static Result<ElfFile> parse(std::span<const std::byte> bytes);

    std::uint16_t type() const {
        return type_;
    }

    std::uint16_t machine() const {
        return machine_;
    }

    std::uint32_t entry_offset() const {
        return entry_offset_;
    }

    std::uint32_t flags() const {
        return flags_;
    }

    const std::vector<ElfSection>& sections() const {
        return sections_;
    }

    const std::vector<ElfSymbol>& symbols() const {
        return symbols_;
    }

    const std::vector<RelocationSectionInfo>& relocation_sections() const {
        return relocation_sections_;
    }

    const std::vector<ImportSymbol>& imports() const {
        return imports_;
    }

    const std::vector<FastRelocationSectionInfo>& fast_relocation_sections() const {
        return fast_relocation_sections_;
    }

    bool has_fast_relocations() const {
        return has_fast_relocations_;
    }

    const ElfSection* find_section(std::string_view name) const;
    Result<std::span<const std::byte>> section_data(const ElfSection& section) const;

private:
    ElfFile() = default;

    std::vector<std::byte> image_;
    std::uint16_t type_ = 0;
    std::uint16_t machine_ = 0;
    std::uint32_t entry_offset_ = 0;
    std::uint32_t flags_ = 0;
    std::vector<ElfSection> sections_;
    std::vector<ElfSymbol> symbols_;
    std::vector<RelocationSectionInfo> relocation_sections_;
    std::vector<ImportSymbol> imports_;
    std::vector<FastRelocationSectionInfo> fast_relocation_sections_;
    bool has_fast_relocations_ = false;
};

} // namespace narval
