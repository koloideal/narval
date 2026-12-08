#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace narval {

enum class RelocationSectionKind {
    Rel,
    Rela,
};

struct ElfSection {
    std::size_t index = 0;
    std::string name;
    std::uint32_t type = 0;
    std::uint32_t flags = 0;
    std::uint32_t address = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t link = 0;
    std::uint32_t info = 0;
    std::uint32_t alignment = 0;
    std::uint32_t entry_size = 0;
};

struct ElfSymbol {
    std::string name;
    std::uint32_t value = 0;
    std::uint32_t size = 0;
    std::uint8_t info = 0;
    std::uint8_t other = 0;
    std::uint16_t section_index = 0;

    bool is_undefined() const {
        return section_index == 0;
    }

    std::uint8_t binding() const {
        return static_cast<std::uint8_t>(info >> 4u);
    }

    std::uint8_t type() const {
        return static_cast<std::uint8_t>(info & 0x0fu);
    }
};

struct RelocationSectionInfo {
    std::size_t index = 0;
    std::string name;
    RelocationSectionKind kind = RelocationSectionKind::Rel;
    std::size_t target_section_index = 0;
    std::size_t relocation_count = 0;
};

struct FastRelocationSectionInfo {
    std::size_t index = 0;
    std::string name;
    std::string target_name;
};

struct ImportSymbol {
    std::string name;
    std::uint32_t hash = 0;
    std::uint8_t elf_type = 0;
};

} // namespace narval
