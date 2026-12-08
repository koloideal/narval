#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/cpu/cpu_context.h>
#include <narval/memory/guest_memory.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/execution_context.h>
#include <optional>
#include <string>
#include <vector>

namespace narval {

struct FuriTimerExpiry {
    std::uint32_t callback = 0;
    std::uint32_t context = 0;
    std::uint32_t timer_handle = 0;
};

class FuriService {
public:
    explicit FuriService(HandleTable& handles);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

    void advance_ticks(std::uint32_t ticks);
    std::uint32_t current_tick() const;
    std::vector<FuriTimerExpiry> collect_expired_timers();

    // Continuation completion: if the blocked wait can now be satisfied, performs
    // the pending operation (consuming a message, acquiring a mutex, ...) and
    // returns the API result code the guest should observe. Returns nullopt
    // while the wait is still unsatisfied.
    std::optional<std::uint32_t> try_satisfy_wait(
        const WaitDescriptor& wait,
        const CpuContext& captured_context,
        GuestMemory& memory);

private:
    struct MutexObject {
        std::uint32_t type = 0;
        bool locked = false;
    };
    struct MessageQueueObject {
        std::uint32_t capacity = 0;
        std::uint32_t message_size = 0;
        std::deque<std::vector<std::byte>> messages;
    };
    struct TimerObject {
        std::uint32_t callback = 0;
        std::uint32_t type = 0;
        std::uint32_t context = 0;
        bool running = false;
        std::uint32_t ticks = 0;
        std::uint32_t expire_tick = 0;
    };
    struct RecordObject {
        std::string name;
    };

    static constexpr std::uint32_t status_ok = 0;
    static constexpr std::uint32_t wait_forever = 0xFFFFFFFFu;
    static constexpr std::uint32_t status_timeout = static_cast<std::uint32_t>(-2);
    static constexpr std::uint32_t status_resource = static_cast<std::uint32_t>(-3);
    static constexpr std::uint32_t status_parameter = static_cast<std::uint32_t>(-4);

    Result<void> mutex_alloc(ApiInvocation& invocation);
    Result<void> mutex_free(ApiInvocation& invocation);
    Result<void> mutex_acquire(ApiInvocation& invocation);
    Result<void> mutex_release(ApiInvocation& invocation);
    Result<void> queue_alloc(ApiInvocation& invocation);
    Result<void> queue_free(ApiInvocation& invocation);
    Result<void> queue_put(ApiInvocation& invocation);
    Result<void> queue_get(ApiInvocation& invocation);
    Result<void> timer_alloc(ApiInvocation& invocation);
    Result<void> timer_free(ApiInvocation& invocation);
    Result<void> timer_start(ApiInvocation& invocation);
    Result<void> timer_restart(ApiInvocation& invocation);
    Result<void> timer_stop(ApiInvocation& invocation);
    Result<void> timer_is_running(ApiInvocation& invocation);
    Result<void> timer_set_thread_priority(ApiInvocation& invocation);
    Result<void> delay_ms(ApiInvocation& invocation);
    Result<void> delay_tick(ApiInvocation& invocation);
    Result<void> kernel_get_tick(ApiInvocation& invocation);
    Result<void> record_open(ApiInvocation& invocation);
    Result<void> record_close(ApiInvocation& invocation);
    Result<void> log_print_format(ApiInvocation& invocation);
    Result<void> dolphin_deed(ApiInvocation& invocation);
    Result<void> crash_implementation(ApiInvocation& invocation);

    HandleTable* handles_;
    std::uint32_t current_tick_ = 0;
};

} // namespace narval
