#include <narval/runtime/scheduler.h>

namespace narval {

const char* to_string(ExecutionContextKind kind) {
    switch(kind) {
    case ExecutionContextKind::Main:
        return "main";
    case ExecutionContextKind::Thread:
        return "thread";
    case ExecutionContextKind::InputCallback:
        return "input-callback";
    case ExecutionContextKind::TimerCallback:
        return "timer-callback";
    }
    return "unknown";
}

const char* to_string(ExecutionContextState state) {
    switch(state) {
    case ExecutionContextState::Ready:
        return "ready";
    case ExecutionContextState::Running:
        return "running";
    case ExecutionContextState::Blocked:
        return "blocked";
    case ExecutionContextState::Finished:
        return "finished";
    }
    return "unknown";
}

const char* to_string(WaitReason reason) {
    switch(reason) {
    case WaitReason::MessageQueueEmpty:
        return "message-queue-empty";
    case WaitReason::MessageQueueFull:
        return "message-queue-full";
    case WaitReason::Delay:
        return "delay";
    case WaitReason::MutexLocked:
        return "mutex-locked";
    case WaitReason::SemaphoreUnavailable:
        return "semaphore-unavailable";
    case WaitReason::ThreadJoin:
        return "thread-join";
    case WaitReason::ViewDispatcherRun:
        return "view-dispatcher-run";
    case WaitReason::StreamReceive:
        return "stream-receive";
    case WaitReason::FileBrowserPick:
        return "file-browser-pick";
    case WaitReason::EventFlag:
        return "event-flag";
    case WaitReason::DialogMessage:
        return "dialog-message";
    }
    return "unknown";
}

ExecutionContextId Scheduler::create_context(ExecutionContextKind kind, GuestPtr entry) {
    const ExecutionContextId id = next_id_++;
    contexts_.push_back(ExecutionContext{id, kind, ExecutionContextState::Ready, entry, std::nullopt});
    ready_.push_back(id);
    return id;
}

Result<void> Scheduler::mark_ready(ExecutionContextId id) {
    ExecutionContext* context = mutable_context(id);
    if(context == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::NotFound, "execution context not found"));
    }
    if(context->state == ExecutionContextState::Finished) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "cannot ready a finished execution context"));
    }
    if(context->state == ExecutionContextState::Blocked) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "cannot ready a blocked execution context without wake"));
    }
    if(context->state != ExecutionContextState::Ready) {
        context->state = ExecutionContextState::Ready;
        context->wait.reset();
        ready_.push_back(id);
    }
    return Result<void>::success();
}

Result<void> Scheduler::block(ExecutionContextId id, WaitDescriptor wait) {
    ExecutionContext* context = mutable_context(id);
    if(context == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::NotFound, "execution context not found"));
    }
    if(context->state == ExecutionContextState::Finished) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "cannot block a finished execution context"));
    }
    context->state = ExecutionContextState::Blocked;
    context->wait = wait;
    return Result<void>::success();
}

Result<void> Scheduler::wake(ExecutionContextId id) {
    ExecutionContext* context = mutable_context(id);
    if(context == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::NotFound, "execution context not found"));
    }
    if(context->state != ExecutionContextState::Blocked) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "only a blocked execution context can be woken"));
    }
    context->state = ExecutionContextState::Ready;
    context->wait.reset();
    ready_.push_back(id);
    return Result<void>::success();
}

Result<void> Scheduler::finish(ExecutionContextId id) {
    ExecutionContext* context = mutable_context(id);
    if(context == nullptr) {
        return Result<void>::failure(Error::make(ErrorCode::NotFound, "execution context not found"));
    }
    context->state = ExecutionContextState::Finished;
    context->wait.reset();
    return Result<void>::success();
}

std::optional<ExecutionContextId> Scheduler::schedule_next() {
    while(!ready_.empty()) {
        const ExecutionContextId id = ready_.front();
        ready_.pop_front();
        ExecutionContext* context = mutable_context(id);
        if(context != nullptr && context->state == ExecutionContextState::Ready) {
            context->state = ExecutionContextState::Running;
            return id;
        }
    }
    return std::nullopt;
}

const ExecutionContext* Scheduler::context(ExecutionContextId id) const {
    for(const auto& context : contexts_) {
        if(context.id == id) return &context;
    }
    return nullptr;
}

std::size_t Scheduler::context_count() const {
    return contexts_.size();
}

std::size_t Scheduler::ready_count() const {
    return ready_.size();
}

ExecutionContext* Scheduler::mutable_context(ExecutionContextId id) {
    for(auto& context : contexts_) {
        if(context.id == id) return &context;
    }
    return nullptr;
}

} // namespace narval
