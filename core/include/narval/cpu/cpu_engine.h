#pragma once

#include <cstdint>
#include <narval/cpu/cpu_context.h>
#include <narval/domain/error.h>
#include <optional>
#include <string>

namespace narval {

struct RunBudget {
    std::uint64_t max_instructions = 100000;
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
};

class CpuEngine {
public:
    virtual ~CpuEngine() = default;

    virtual Result<void> restore(const CpuContext& context) = 0;
    virtual Result<CpuContext> capture() const = 0;
    virtual Result<RunOutcome> run_slice(RunBudget budget) = 0;
};

const char* to_string(RunStopReason reason);

} // namespace narval
