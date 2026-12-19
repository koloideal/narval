#pragma once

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
