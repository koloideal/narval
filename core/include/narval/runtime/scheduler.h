#pragma once

#include <deque>
#include <narval/domain/error.h>
#include <narval/runtime/execution_context.h>
#include <optional>
#include <vector>

namespace narval {

class Scheduler {
public:
    ExecutionContextId create_context(ExecutionContextKind kind, GuestPtr entry);
    Result<void> mark_ready(ExecutionContextId id);
    Result<void> block(ExecutionContextId id, WaitDescriptor wait);
    Result<void> wake(ExecutionContextId id);
    Result<void> finish(ExecutionContextId id);
    std::optional<ExecutionContextId> schedule_next();

    const ExecutionContext* context(ExecutionContextId id) const;
    std::size_t context_count() const;
    std::size_t ready_count() const;

private:
    ExecutionContext* mutable_context(ExecutionContextId id);

    std::vector<ExecutionContext> contexts_;
    std::deque<ExecutionContextId> ready_;
    ExecutionContextId next_id_ = 1;
};

} // namespace narval
