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

/** Thread module: green-thread lifecycle, states, joins, kernel identity — the furi_thread.c seam. */
#include "furi_internal.h"

namespace narval {
Result<void> FuriService::kernel_get_tick(ApiInvocation& invocation) {
    invocation.set_result_u64(current_tick_);
    return Result<void>::success();
}

Result<void> FuriService::timer_set_thread_priority(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::vector<std::pair<std::uint32_t, std::shared_ptr<FuriService::ThreadObject>>> FuriService::live_threads() {
    std::vector<std::pair<std::uint32_t, std::shared_ptr<ThreadObject>>> live;
    handles_->for_each<ThreadObject>([&](std::uint32_t handle, std::shared_ptr<ThreadObject> thread) {
        if(thread->started && !thread->finished) {
            live.emplace_back(handle, thread);
        }
    });
    return live;
}

void FuriService::mark_thread_blocked(std::shared_ptr<ThreadObject> thread, WaitDescriptor wait) {
    thread->blocked = true;
    thread->wait = wait;
}

void FuriService::wake_thread(std::shared_ptr<ThreadObject> thread, std::uint32_t result) {
    thread->context.r[0] = result;
    // The resume point is the return address captured at the blocking thunk
    // entry; it is always a nonzero guest code address when the capture chain
    // is intact. Resuming at pc=0 would surface as a cryptic null-fetch fault
    // far from the corruption that caused it, so fail loudly here instead.
    if(thread->context.lr == 0) {
        fprintf(stderr, "[thread] '%s' woke with lr=0 — captured context corrupted, retiring thread\n",
            thread->name.c_str());
        thread->finished = true;
        thread->blocked = false;
        thread->wait = std::nullopt;
        return;
    }
    thread->context.pc = thread->context.lr;
    thread->blocked = false;
    thread->wait = std::nullopt;
}

Result<void> FuriService::thread_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<ThreadObject>();
    object->stack_size = 2048;
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::thread_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread && thread->stack_ptr != 0) (void)heap_->free(GuestPtr{thread->stack_ptr});
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(!thread) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // Entry/context are configured through furi_thread_alloc_ex style fields
    // captured at alloc time in firmware; simple furi_thread_alloc apps use
    // furi_thread_set_*. For alloc_ex the entry arrives as ctor arguments and
    // is stored by the dedicated handlers below.
    thread->started = true;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::thread_join(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(!thread || thread->finished) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::ThreadJoin;
    wait.object_handle = handle.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> FuriService::thread_get_return_code(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    invocation.set_result_u32(static_cast<std::uint32_t>(thread ? thread->return_value : 0));
    return Result<void>::success();
}

Result<void> FuriService::thread_get_id(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_name(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) {
        auto ptr = arg(invocation, 1);
        if(ptr && ptr.value() != 0) {
            auto name = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
            if(name) thread->name = std::move(name.value());
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_get_state(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_set(ApiInvocation& invocation) {
    // furi_thread_flags_set(FuriThreadId, flags): furi_thread_get_current_id
    // yields the stable pseudo id 0x10000001 and the cooperative scheduler
    // has a single flag word per context, so all ids share one object.
    auto flags = arg(invocation, 1);
    if(shared_thread_flags_handle_ == 0) {
        shared_thread_flags_handle_ = handles_->insert(std::make_shared<EventFlagObject>());
    }
    auto object = handles_->get<EventFlagObject>(shared_thread_flags_handle_);
    if(object && flags) object->flags |= flags.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_clear_current(ApiInvocation& invocation) {
    // Firmware: xTaskNotifyAndQuery with zero set-bits on the current task —
    // clears the mask bits passed in r0 and returns the pre-clear value.
    auto mask = arg(invocation, 0);
    auto object = shared_thread_flags_handle_ != 0
        ? handles_->get<EventFlagObject>(shared_thread_flags_handle_) : nullptr;
    const std::uint32_t before = object ? object->flags : 0;
    if(object) object->flags &= ~(mask ? mask.value() : 0xffffffffu);
    invocation.set_result_u32(before);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_get(ApiInvocation& invocation) {
    auto object = shared_thread_flags_handle_ != 0
        ? handles_->get<EventFlagObject>(shared_thread_flags_handle_) : nullptr;
    invocation.set_result_u32(object ? object->flags : 0);
    return Result<void>::success();
}

Result<void> FuriService::thread_yield(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_alloc_ex(ApiInvocation& invocation) {
    // Firmware signature: furi_thread_alloc_ex(name, stack_size, callback,
    // context) — the entry point is the THIRD argument. Reading it as the
    // first makes the thread start at the name string and die executing
    // text bytes, which is exactly the dead-worker freeze pattern.
    auto name_ptr = arg(invocation, 0);
    auto stack_size = arg(invocation, 1);
    auto entry = arg(invocation, 2);
    auto context = arg(invocation, 3);
    if(!stack_size || !entry) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "thread alloc_ex args"));
    }
    auto object = std::make_shared<ThreadObject>();
    object->entry = entry.value();
    object->stack_size = stack_size.value();
    object->context_arg = context.has_value() ? context.value() : 0;
    if(name_ptr && name_ptr.value() != 0) {
        auto name = read_guest_cstring(invocation.memory(), GuestPtr{name_ptr.value()});
        if(name) object->name = std::move(name.value());
    }
    invocation.set_result_u32(handles_->insert(object));
    return Result<void>::success();
}

Result<void> FuriService::kernel_tick_frequency(ApiInvocation& invocation) {
    invocation.set_result_u32(1000);
    return Result<void>::success();
}

Result<void> FuriService::kernel_lock(ApiInvocation& invocation) {
    // Verified against firmware/furi/core/kernel.h:41-47 and kernel.c:39-67:
    // lock returns the previous state (0 unlocked, 1 locked) and enters the
    // locked state. Narval has no preemption between host service calls, so
    // this is a software state transition only — no scheduler is suspended.
    const std::int32_t previous = kernel_lock_state_;
    kernel_lock_state_ = 1;
    invocation.set_result_u32(static_cast<std::uint32_t>(previous));
    return Result<void>::success();
}

Result<void> FuriService::kernel_unlock(ApiInvocation& invocation) {
    // firmware/furi/core/kernel.c:69-92: unlock likewise returns the
    // previous state while ending in the unlocked state.
    const std::int32_t previous = kernel_lock_state_;
    kernel_lock_state_ = 0;
    invocation.set_result_u32(static_cast<std::uint32_t>(previous));
    return Result<void>::success();
}

Result<void> FuriService::kernel_restore_lock(ApiInvocation& invocation) {
    // Verified against firmware/furi/core/kernel.h:56-66 and
    // kernel.c:94-119: restore accepts exactly 0/1, applies that state, and
    // returns the new state; any other value is FuriStatusError (-1) and does
    // not represent a valid new lock state.
    auto lock = arg(invocation, 0);
    if(!lock) return Result<void>::failure(lock.error());
    const std::int32_t value = static_cast<std::int32_t>(lock.value());
    if(value == 0 || value == 1) {
        kernel_lock_state_ = value;
        invocation.set_result_u32(static_cast<std::uint32_t>(value));
    } else {
        invocation.set_result_u32(static_cast<std::uint32_t>(-1));
    }
    return Result<void>::success();
}

Result<void> FuriService::thread_set_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto entry = arg(invocation, 1);
    if(!handle || !entry) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set callback args"));
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) thread->entry = entry.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ctx = arg(invocation, 1);
    if(!handle || !ctx) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set context args"));
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) thread->context_arg = ctx.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_stack_size(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto size = arg(invocation, 1);
    if(!handle || !size) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set stack args"));
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) thread->stack_size = size.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_appid(ApiInvocation& invocation) {
    // Verified against firmware/furi/core/thread.h:188-196 and
    // thread.c:285-293: furi_thread_set_appid(FuriThread*, const char*)
    // copies the string into per-thread metadata; NULL clears it. Firmware
    // additionally requires the thread to be stopped; accepting the metadata
    // update here is the non-crashing minimal runtime behavior.
    auto handle = arg(invocation, 0);
    auto appid_ptr = arg(invocation, 1);
    if(!handle || !appid_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "set appid args"));
    }
    auto thread = handles_->get<ThreadObject>(handle.value());
    if(thread) {
        if(appid_ptr.value() == 0) {
            thread->appid.clear();
        } else {
            auto appid = read_guest_cstring(invocation.memory(), GuestPtr{appid_ptr.value()});
            if(!appid) return Result<void>::failure(appid.error());
            thread->appid = std::move(appid.value());
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_set_stdout_callback(ApiInvocation& invocation) {
    // Verified against firmware/furi/core/thread.h:497-500, thread.c:783-788
    // and targets/f7/api_symbols.csv:1961: the exported firmware signature is
    // furi_thread_set_stdout_callback(FuriThreadStdoutWriteCallback, void*) —
    // it targets the CURRENT thread; there is no FuriThread* first argument in
    // the pinned firmware. Narval does not route stdout yet, but stores the
    // callback/context in the executing worker object (or the host-side main
    // thread metadata object when called from the main context).
    //
    // Compatibility note: some corpus documentation described an older
    // (thread, callback) shape. Handles are small integers while guest code
    // pointers live in the loaded-image window, so if r0 resolves as a
    // ThreadObject we accept that legacy shape harmlessly; the verified
    // current-firmware shape above remains the primary interpretation.
    auto first = arg(invocation, 0);
    auto second = arg(invocation, 1);
    if(!first || !second) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "stdout callback args"));
    }

    std::shared_ptr<ThreadObject> target;
    std::uint32_t callback = first.value();
    std::uint32_t context = second.value();
    if(auto explicit_thread = handles_->get<ThreadObject>(first.value())) {
        target = std::move(explicit_thread);
        callback = second.value();
        context = 0;
    } else if(executing_thread_handle_ != 0) {
        target = handles_->get<ThreadObject>(executing_thread_handle_);
        if(!target) target = main_thread_object_;
    } else {
        target = main_thread_object_;
    }

    if(target) {
        target->stdout_callback = callback;
        target->stdout_context = context;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> FuriService::thread_flags_wait(ApiInvocation& invocation) {
    // furi_thread_flags_wait(flags, options, timeout): same semantics as
    // event_flag_wait on the calling thread's flag word. Timer callbacks
    // (dab_timer's 1 Hz ticker) set flags via furi_thread_flags_set.
    auto flags = arg(invocation, 0);
    auto options = arg(invocation, 1);
    auto timeout = arg(invocation, 2);
    if(!flags || !options || !timeout) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "thread flags wait args"));
    }
    if(shared_thread_flags_handle_ == 0) {
        shared_thread_flags_handle_ = handles_->insert(std::make_shared<EventFlagObject>());
    }
    auto object = handles_->get<EventFlagObject>(shared_thread_flags_handle_);
    const bool wait_all = (options.value() & 0x2u) != 0;
    const bool matched = wait_all
        ? (object->flags & flags.value()) == flags.value()
        : (object->flags & flags.value()) != 0;
    if(matched) {
        const std::uint32_t result = object->flags & flags.value();
        if((options.value() & 0x4u) == 0) object->flags &= ~flags.value();
        invocation.set_result_u32(result);
        return Result<void>::success();
    }
    if(timeout.value() == 0) {
        invocation.set_result_u32(status_timeout);
        return Result<void>::success();
    }
    object->wait_mask = flags.value();
    object->wait_options = options.value();
    WaitDescriptor wait;
    wait.reason = WaitReason::EventFlag;
    wait.object_handle = shared_thread_flags_handle_;
    if(timeout.value() != 0xffffffffu) wait.wake_tick = current_tick_ + timeout.value();
    invocation.request_block(wait, status_timeout);
    return Result<void>::success();
}

Result<void> FuriService::pseudo_thread_id(ApiInvocation& invocation) {
    // Cooperative scheduler: the calling context's identity is not observable
    // through a pointer, so a stable pseudo id distinguishes "some thread".
    invocation.set_result_u32(0x10000001u);
    return Result<void>::success();
}

} // namespace narval
