#include <narval/cpu/cpu_engine.h>

namespace narval {

const char* to_string(RunStopReason reason) {
    switch(reason) {
    case RunStopReason::BudgetExhausted:
        return "budget-exhausted";
    case RunStopReason::Finished:
        return "finished";
    case RunStopReason::ApiThunkHit:
        return "api-thunk-hit";
    case RunStopReason::MemoryFault:
        return "memory-fault";
    case RunStopReason::InvalidInstruction:
        return "invalid-instruction";
    case RunStopReason::EngineError:
        return "engine-error";
    }
    return "unknown";
}

} // namespace narval
