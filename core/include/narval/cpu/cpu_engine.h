#pragma once

#include <array>
#include <functional>
#include <cstdint>
#include <narval/cpu/cpu_context.h>
#include <narval/cpu/mmio_device.h>
#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <cstddef>
#include <optional>
#include <string>

namespace narval {

struct RunBudget {
    std::uint64_t max_instructions = 100000;
    std::uint32_t stop_pc = 0;
    bool has_stop_pc = false;
};

enum class RunStopReason {
    BudgetExhausted,
    Finished,
    ApiThunkHit,
    MemoryFault,
    InvalidInstruction,
    EngineError,
};

// In-hook fast dispatch contract. When a thunk is hit, the engine can —
// instead of stopping emulation — read the argument registers, hand them to
// a host handler, write back the result and resume the guest at lr, all
// inside the hook. The unicorn semantics this relies on are pinned by
// tests/test_hook_pc_redirect_probe.cpp: a pc write with the thumb bit set
// wins over the remaining instructions of the current translation block,
// so the thunk body never executes.
struct ThunkFastRegs {
    std::array<std::uint32_t, 4> r{};
    std::uint32_t sp = 0;
    std::uint32_t lr = 0;
    std::uint32_t thunk_pc = 0;
};

struct FastThunkResult {
    // handled=false means "use the classic emu_stop dispatch path" — either
    // the call is not fast-path eligible, or it blocked: the handler already
    // ran in that case, and the session recovers the outcome from the slot
    // the fast handler filled rather than dispatching a second time.
    bool handled = false;
    bool has_r1 = false;
    std::uint32_t r0 = 0;
    std::uint32_t r1 = 0;
};

using FastThunkHandler = std::function<FastThunkResult(const ThunkFastRegs& regs)>;

struct RunOutcome {
    RunStopReason reason = RunStopReason::EngineError;
    std::uint64_t instructions_executed = 0;
    std::uint32_t pc = 0;
    std::optional<std::string> diagnostic;
    // Guest address of the faulting access when reason == MemoryFault.
    std::uint32_t fault_address = 0;
};

class CpuEngine {
public:
    virtual ~CpuEngine() = default;

    // baseline, when non-null, is the state qemu already holds (the capture
    // taken at dispatch entry): implementations may skip writing registers
    // whose values match it. Context switches must pass nullptr — guest
    // execution invalidates any earlier snapshot wholesale.
    virtual Result<void> restore(const CpuContext& context, const CpuContext* baseline = nullptr) = 0;
    virtual Result<CpuContext> capture() const = 0;
    virtual Result<RunOutcome> run_slice(RunBudget budget) = 0;

    // Installs the in-hook fast dispatch handler. Nullopt/empty disables the
    // fast path entirely — every thunk hit stops emulation as before.
    virtual void set_fast_thunk_handler(FastThunkHandler handler) = 0;
    virtual Result<void> set_api_thunk_region(GuestPtr base, std::size_t size) = 0;
    // Attach an MMIO device to a guest window; accesses inside it are served by
    // the device callbacks rather than RAM. Optional engine capability.
    virtual Result<void> map_mmio(GuestPtr base, std::size_t size, MmioDevice& device) {
        (void)base;
        (void)size;
        (void)device;
        return Result<void>::failure(
            Error::make(ErrorCode::Unsupported, "engine does not support MMIO windows"));
    }
};

const char* to_string(RunStopReason reason);

} // namespace narval
