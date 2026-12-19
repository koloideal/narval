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
    std::array<std::uint32_t, 32> s{};
    std::uint32_t fpscr = 0;
    // Host-side engine metadata, never guest-visible: which execution
    // generation this capture belongs to. Selective restore diffs against a
    // baseline capture, but any nested guest execution between capture and
    // restore (a handler invoking guest callbacks synchronously) invalidates
    // qemu state wholesale — the engine compares generations and falls back
    // to a full write on mismatch. Zero means "no generation information":
    // engines that never stamp it always take the full-write path.
    std::uint64_t engine_generation = 0;
};

} // namespace narval
