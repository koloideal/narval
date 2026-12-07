#pragma once

#include <cstdint>
#include <string_view>

namespace narval {

constexpr std::uint32_t elf_symbol_hash(std::string_view name) {
    std::uint32_t hash = 0x1505;
    for(unsigned char c : name) {
        hash = hash * 33u + c;
    }
    return hash;
}

} // namespace narval
