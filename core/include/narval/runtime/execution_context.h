#pragma once

#include <cstdint>
#include <narval/domain/guest_ptr.h>
#include <optional>

namespace narval {

using ExecutionContextId = std::uint32_t;

enum class ExecutionContextKind {
    Main,
    Thread,
    InputCallback,
    TimerCallback,
};

enum class ExecutionContextState {
    Ready,
    Running,
    Blocked,
    Finished,
};

enum class WaitReason {
    MessageQueueEmpty,
    MessageQueueFull,
    Delay,
    MutexLocked,
    SemaphoreUnavailable,
    ThreadJoin,
    ViewDispatcherRun,
    StreamReceive,
    FileBrowserPick,
    EventFlag,
    DialogMessage,
};

struct WaitDescriptor {
    WaitReason reason = WaitReason::Delay;
    std::uint32_t object_handle = 0;
    std::optional<std::uint64_t> wake_tick;
};

struct ExecutionContext {
    ExecutionContextId id = 0;
    ExecutionContextKind kind = ExecutionContextKind::Main;
    ExecutionContextState state = ExecutionContextState::Ready;
    GuestPtr entry;
    std::optional<WaitDescriptor> wait;
};

const char* to_string(ExecutionContextKind kind);
const char* to_string(ExecutionContextState state);
const char* to_string(WaitReason reason);

} // namespace narval
