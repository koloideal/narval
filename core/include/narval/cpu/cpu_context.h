#pragma once

#include <array>
#include <cstdint>

namespace narval {

struct CpuContext {
    std::array<std::uint32_t, 13> r{};
    std::uint32_t sp = 0;
    std::uint32_t lr = 0;
    std::uint32_t pc = 0;
    std::uint32_t cpsr = 0;
};

} // namespace narval
