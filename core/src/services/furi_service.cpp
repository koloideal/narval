#include <narval/services/furi_service.h>

#include <narval/memory/guest_string.h>
#include <utility>

namespace narval {
namespace {

Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

Result<void> invalid_timer() {
    return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid timer handle"));
}

} // namespace

FuriService::FuriService(HandleTable& handles) : handles_(&handles) {}

Result<void> FuriService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (FuriService::*)(ApiInvocation&)> handlers[] = {
        {"furi_mutex_alloc", &FuriService::mutex_alloc},
        {"furi_mutex_free", &FuriService::mutex_free},
        {"furi_mutex_acquire", &FuriService::mutex_acquire},
        {"furi_mutex_release", &FuriService::mutex_release},
        {"furi_message_queue_alloc", &FuriService::queue_alloc},
        {"furi_message_queue_free", &FuriService::queue_free},
        {"furi_message_queue_put", &FuriService::queue_put},
        {"furi_message_queue_get", &FuriService::queue_get},
        {"furi_timer_alloc", &FuriService::timer_alloc},
        {"furi_timer_free", &FuriService::timer_free},
        {"furi_timer_start", &FuriService::timer_start},
        {"furi_timer_restart", &FuriService::timer_restart},
        {"furi_timer_stop", &FuriService::timer_stop},
        {"furi_timer_is_running", &FuriService::timer_is_running},
        {"furi_timer_set_thread_priority", &FuriService::timer_set_thread_priority},
        {"furi_record_open", &FuriService::record_open},
        {"furi_record_close", &FuriService::record_close},
        {"furi_log_print_format", &FuriService::log_print_format},
        {"dolphin_deed", &FuriService::dolphin_deed},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

void FuriService::advance_ticks(std::uint32_t ticks) {
    current_tick_ += ticks;
}

std::uint32_t FuriService::current_tick() const {
    return current_tick_;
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

Result<void> FuriService::mutex_alloc(ApiInvocation& invocation) {
    auto type = arg(invocation, 0);
    if(!type) return Result<void>::failure(type.error());
    auto object = std::make_shared<MutexObject>();
    object->type = type.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::mutex_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::mutex_acquire(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto mutex = handles_->get<MutexObject>(handle.value());
    if(mutex == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else {
        mutex->locked = true;
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::mutex_release(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto mutex = handles_->get<MutexObject>(handle.value());
    if(mutex == nullptr) {
        invocation.set_result_u32(status_parameter);
    } else {
        mutex->locked = false;
        invocation.set_result_u32(status_ok);
    }
    return Result<void>::success();
}

Result<void> FuriService::queue_alloc(ApiInvocation& invocation) {
    auto count = arg(invocation, 0);
    if(!count) return Result<void>::failure(count.error());
    auto size = arg(invocation, 1);
    if(!size) return Result<void>::failure(size.error());
    if(count.value() == 0 || size.value() == 0 || size.value() > 4096) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto object = std::make_shared<MessageQueueObject>();
    object->capacity = count.value();
    object->message_size = size.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::queue_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::queue_put(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto message_ptr = arg(invocation, 1);
    if(!message_ptr) return Result<void>::failure(message_ptr.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(status_parameter);
        return Result<void>::success();
    }
    if(queue->messages.size() >= queue->capacity) {
        invocation.set_result_u32(status_timeout);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{message_ptr.value()}, queue->message_size);
    if(!bytes) return Result<void>::failure(bytes.error());
    queue->messages.push_back(std::move(bytes.value()));
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
}

Result<void> FuriService::queue_get(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto message_ptr = arg(invocation, 1);
    if(!message_ptr) return Result<void>::failure(message_ptr.error());
    auto queue = handles_->get<MessageQueueObject>(handle.value());
    if(queue == nullptr) {
        invocation.set_result_u32(status_parameter);
        return Result<void>::success();
    }
    if(queue->messages.empty()) {
        invocation.set_result_u32(status_timeout);
        return Result<void>::success();
    }
    auto written = invocation.memory().write(GuestPtr{message_ptr.value()}, queue->messages.front());
    if(!written) return written;
    queue->messages.pop_front();
    invocation.set_result_u32(status_ok);
    return Result<void>::success();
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

Result<void> FuriService::timer_set_thread_priority(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::record_open(ApiInvocation& invocation) {
    auto name_ptr = arg(invocation, 0);
    if(!name_ptr) return Result<void>::failure(name_ptr.error());
    auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
    if(!name) return Result<void>::failure(name.error());
    auto object = std::make_shared<RecordObject>();
    object->name = name.value();
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::record_close(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::log_print_format(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::dolphin_deed(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
