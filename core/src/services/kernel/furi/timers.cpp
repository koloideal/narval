#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <narval/services/kernel/furi_service.h>

#include <narval/memory/guest_string.h>
#include <narval/services/kernel/guest_printf.h>
#include <utility>
#include <vector>

/** Timer module: periodic/one-shot timers, event-loop timers, tick advance — the furi_timer.c seam. */
#include "furi_internal.h"

namespace narval {
void FuriService::advance_ticks(std::uint32_t ticks) {
    current_tick_ += ticks;
}

std::vector<FuriTimerExpiry> FuriService::collect_expired_timers() {
    std::vector<FuriTimerExpiry> expired;
    handles_->for_each<TimerObject>([&](std::uint32_t handle, std::shared_ptr<TimerObject> timer) {
        if(!timer->running) return;
        if(static_cast<std::int32_t>(current_tick_ - timer->expire_tick) < 0) return;

        expired.push_back(FuriTimerExpiry{timer->callback, timer->context, handle});
        if(timer->type == 1 && timer->ticks != 0) {
            timer->expire_tick += timer->ticks;
            if(static_cast<std::int32_t>(current_tick_ - timer->expire_tick) >= 0) {
                timer->expire_tick = current_tick_ + timer->ticks;
            }
        } else {
            timer->running = false;
        }
    });
    return expired;
}

Result<void> FuriService::timer_alloc(ApiInvocation& invocation) {
    auto callback = arg(invocation, 0);
    if(!callback) return Result<void>::failure(callback.error());
    auto type = arg(invocation, 1);
    if(!type) return Result<void>::failure(type.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    auto object = std::make_shared<TimerObject>();
    object->callback = callback.value();
    object->type = type.value();
    object->context = context.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::timer_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::timer_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto ticks = arg(invocation, 1);
    if(!ticks) return Result<void>::failure(ticks.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    if(timer == nullptr) return invalid_timer();
    timer->ticks = ticks.value();
    timer->expire_tick = current_tick_ + ticks.value();
    timer->running = true;
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::timer_restart(ApiInvocation& invocation) {
    return timer_start(invocation);
}

Result<void> FuriService::timer_stop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    if(timer == nullptr) return invalid_timer();
    timer->running = false;
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::timer_is_running(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    invocation.set_result_u32(timer != nullptr && timer->running ? 1u : 0u);
    return Result<void>::success();
}

Result<void> FuriService::ms_to_ticks(ApiInvocation& invocation) {
    auto ms = arg(invocation, 0);
    invocation.set_result_u32(ms ? ms.value() : 0);
    return Result<void>::success();
}

Result<void> FuriService::event_loop_timer_alloc(ApiInvocation& invocation) {
    // furi_event_loop_timer_alloc(loop, callback, type, period_ticks, context):
    // modelled on the shared timer object; period is stored for start().
    auto callback = arg(invocation, 1);
    auto type = arg(invocation, 2);
    auto period = arg(invocation, 3);
    auto context = arg(invocation, 4);
    if(!callback || !type || !period || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "event loop timer args"));
    }
    auto object = std::make_shared<TimerObject>();
    object->callback = callback.value();
    object->type = type.value();
    object->context = context.value();
    object->ticks = period.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::event_loop_timer_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto timer = handles_->get<TimerObject>(handle.value());
    if(timer == nullptr) return invalid_timer();
    timer->expire_tick = current_tick_ + timer->ticks;
    timer->running = true;
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

} // namespace narval
