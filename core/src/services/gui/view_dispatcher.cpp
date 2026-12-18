#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <narval/services/gui/gui_service.h>

#include <narval/services/kernel/furi_service.h>
#include <narval/storage/virtual_filesystem.h>

#include <narval/application/fap_image_loader.h>
#include <narval/services/system/firmware_assets.h>

#include <algorithm>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/gui/u8g2_font.h>
#include <utility>


/** View and dispatcher module: view models, view holders, dispatcher event loop and navigation — the view_i.c/view_dispatcher_i.c seam. */
#include "gui_internal.h"

namespace narval {
Result<void> GuiService::view_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(publish_view(std::make_shared<ViewObject>(), invocation));
    return Result<void>::success();
}

Result<void> GuiService::view_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(view && view->model_ptr != 0) (void)heap_->free(GuestPtr{view->model_ptr});
    std::uint32_t real_handle = handle.value();
    if(view && view->guest_struct.value != 0) {
        auto it = view_ptr_map_.find(handle.value());
        if(it != view_ptr_map_.end()) real_handle = it->second;
        view_ptr_map_.erase(view->guest_struct.value);
        (void)heap_->free(view->guest_struct);
    }
    handles_->remove(real_handle);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_draw_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    view->draw_callback = callback.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_input_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    view->input_callback = callback.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto context = arg(invocation, 1);
    if(!context) return Result<void>::failure(context.error());
    view->context = context.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_allocate_model(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto size = arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    if(view->model_ptr != 0) (void)heap_->free(GuestPtr{view->model_ptr});
    auto allocation = heap_->allocate(std::max<std::uint32_t>(size.value(), 1), 4);
    if(!allocation) return Result<void>::failure(allocation.error());
    view->model_ptr = allocation.value().value;
    view->model_size = size.value();
    if(auto type = arg(invocation, 1)) view->model_type = type.value();
    sync_view_struct(*view, invocation);
    std::vector<std::byte> zeroes(size.value(), std::byte{0});
    (void)invocation.memory().write(allocation.value(), zeroes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_get_model(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    invocation.set_result_u32(view->model_ptr);
    return Result<void>::success();
}

Result<void> GuiService::view_commit_model(ApiInvocation& invocation) {
    if(auto dispatcher = active_dispatcher()) {
        dispatcher->redraw_pending = true;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_orientation(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = resolve_view(handle.value());
    if(!view) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view handle"));
    auto orientation = arg(invocation, 1);
    if(!orientation) return Result<void>::failure(orientation.error());
    view->orientation = orientation.value();
    sync_view_struct(*view, invocation);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_alloc(ApiInvocation& invocation) {
    auto object = std::make_shared<ViewDispatcherObject>();
    const std::uint32_t handle = handles_->insert(object);
    // Firmware-internal apps dereference struct ViewDispatcher directly:
    //   +0x04 event_loop, +0x10 gui, +0x14 view_port
    // and struct ViewPort inside it (offsets verified against guest reads in
    // esubghz_chat: ldr [vp,#0x10] draw_cb, ldr [vp,#0x18] input_cb — matching
    // {gui,mutex,is_enabled,orientation:u32,...} packing):
    //   +0x10 draw_callback, +0x14 draw_ctx, +0x18 input_callback, +0x1c input_ctx
    // Structs are materialized in guest memory with synthetic-thunk callbacks
    // so a saved-and-chained callback lands back in host dispatch.
    auto dp = heap_->allocate(0x40, 4);
    auto vp = heap_->allocate(0x28, 4);
    auto gui = heap_->allocate(0x10, 4);
    if(!dp || !vp || !gui) {
        invocation.set_result_u32(handle);
        return Result<void>::success();
    }
    object->struct_ptr = dp.value().value;
    object->view_port_ptr = vp.value().value;
    dispatcher_ptr_map_[object->struct_ptr] = handle;
    dispatcher_view_port_map_[object->view_port_ptr] = handle;
    auto put = [&](std::uint32_t addr, std::uint32_t value) {
        const std::vector<std::byte> word{
            static_cast<std::byte>(value & 0xffu),
            static_cast<std::byte>((value >> 8u) & 0xffu),
            static_cast<std::byte>((value >> 16u) & 0xffu),
            static_cast<std::byte>((value >> 24u) & 0xffu)};
        (void)invocation.memory().write(GuestPtr{addr}, word);
    };
    put(object->struct_ptr + 0x10, gui.value().value);
    put(object->struct_ptr + 0x14, object->view_port_ptr);
    const std::uint32_t v = object->view_port_ptr;
    put(v + 0x00, gui.value().value);
    put(v + 0x08, 1); // is_enabled
    // Legacy firmware-layout slot: apps built against pre-orientation
    // ViewPort headers (esubghz_chat) read the original draw callback at
    // +0x0c when installing a hook and chain through it later — a zero here
    // is a null-function-pointer crash. The thunk is resolution-resilient,
    // and the mid-layout orientation field sharing this word is not consumed
    // host-side.
    put(v + 0x0c, dispatcher_draw_thunk_);
    put(v + 0x10, dispatcher_draw_thunk_);
    // +0x14 is a layout-conflicted slot: legacy-layout apps (esubghz_chat)
    // read the original INPUT callback here and chain through it — a raw
    // struct pointer is jumped to as code and crashes. Mid-layout draw
    // chains read it as the opaque draw context: passing the input thunk as
    // context merely fails dispatcher resolution inside the draw thunk,
    // which is a safe no-op. Callable beats resolvable here because the
    // chained call carries the dispatcher as its context argument anyway.
    put(v + 0x14, dispatcher_input_thunk_);
    put(v + 0x18, dispatcher_input_thunk_);
    // input ctx at +0x1c stays the dispatcher struct: mid-layout input
    // chains pass it to the input thunk, which resolves it host-side.
    put(v + 0x1c, object->struct_ptr); // input ctx = dispatcher
    invocation.set_result_u32(object->struct_ptr);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    const std::uint32_t value = handle.value();
    const std::uint32_t real_handle =
        dispatcher_ptr_map_.count(value) ? dispatcher_ptr_map_[value] : value;
    auto dispatcher = resolve_dispatcher(value);
    if(dispatcher) {
        dispatcher_ptr_map_.erase(dispatcher->struct_ptr);
        dispatcher_view_port_map_.erase(dispatcher->view_port_ptr);
        if(dispatcher->struct_ptr) (void)heap_->free(GuestPtr{dispatcher->struct_ptr});
        if(dispatcher->view_port_ptr) (void)heap_->free(GuestPtr{dispatcher->view_port_ptr});
    }
    if(attached_dispatcher_ == value || attached_dispatcher_ == real_handle) attached_dispatcher_ = 0;
    handles_->remove(real_handle);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_attach_to_gui(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->attached = true;
    attached_dispatcher_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_add_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    auto view_handle = arg(invocation, 2);
    if(!view_id || !view_handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "add view args"));
    dispatcher->views[view_id.value()] = view_handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_remove_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    if(!view_id) return Result<void>::failure(view_id.error());
    dispatcher->views.erase(view_id.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_switch_to_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto view_id = arg(invocation, 1);
    if(!view_id) return Result<void>::failure(view_id.error());

    auto old_it = dispatcher->views.find(dispatcher->current_view);
    if(old_it != dispatcher->views.end() && dispatcher->current_view != view_id.value()) {
        auto old_view = resolve_view(old_it->second);
        if(old_view && old_view->exit_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{old_view->exit_callback};
            work.args = {old_view->context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "view-exit";
            work_queue_->push(std::move(work));
        }
    }

    dispatcher->current_view = view_id.value();
    dispatcher->redraw_pending = true;

    auto new_it = dispatcher->views.find(view_id.value());
    if(new_it != dispatcher->views.end()) {
        auto new_view = resolve_view(new_it->second);
        if(new_view && new_view->enter_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{new_view->enter_callback};
            work.args = {new_view->context, 0, 0, 0};
            work.arg_count = 1;
            work.debug_name = "view-enter";
            work_queue_->push(std::move(work));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_run(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->running = true;
    dispatcher->redraw_pending = true;
    if(dispatcher->should_exit) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    WaitDescriptor wait;
    wait.reason = WaitReason::ViewDispatcherRun;
    wait.object_handle = handle.value();
    invocation.request_block(wait, 0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_stop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    dispatcher->should_exit = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_event_callback_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto context = arg(invocation, 1);
    if(!context) return Result<void>::failure(context.error());
    dispatcher->event_context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_enable_queue(ApiInvocation& invocation) {
    // Firmware: UNUSED(view_dispatcher) — a legacy no-op kept for abi
    // compatibility. Registered so lenient resolution stops reporting it
    // as a stub; the correct behavior is literally doing nothing.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_navigation_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    dispatcher->navigation_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_custom_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    dispatcher->custom_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_input_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    dispatcher->input_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_send_custom_event(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto event = arg(invocation, 1);
    if(!event) return Result<void>::failure(event.error());
    if(dispatcher->custom_callback != 0) {
        GuestWorkItem item;
        item.function = GuestPtr{dispatcher->custom_callback};
        item.args = {dispatcher->event_context, event.value(), 0, 0};
        item.arg_count = 2;
        item.debug_name = "view-custom-event";
        work_queue_->push(std::move(item));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_set_tick_event_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    auto callback = arg(invocation, 1);
    auto period = arg(invocation, 2);
    if(!period || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "tick args"));
    dispatcher->tick_period = period.value();
    dispatcher->tick_callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewHolderObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_holder_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(holder && view_holder_ == holder) view_holder_.reset();
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_set_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto view_handle = arg(invocation, 1);
    if(!handle || !view_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "view holder args"));
    }
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(!holder) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view holder"));
    holder->view_handle = view_handle.value();
    holder->dirty = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_set_back_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle) return Result<void>::failure(handle.error());
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(holder) {
        holder->back_callback = callback ? callback.value() : 0;
        holder->back_context = context ? context.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_holder_attach_to_gui(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto holder = handles_->get<ViewHolderObject>(handle.value());
    if(!holder) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view holder"));
    holder->attached = true;
    holder->dirty = true;
    view_holder_ = holder;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_dispatcher_get_event_loop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto dispatcher = resolve_dispatcher(handle.value());
    if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view dispatcher"));
    if(dispatcher->event_loop_handle == 0) {
        dispatcher->event_loop_handle = handles_->insert(std::make_shared<EmptyScreenObject>());
        if(dispatcher->struct_ptr) {
            const std::uint32_t v = dispatcher->event_loop_handle;
            const std::vector<std::byte> word{
                static_cast<std::byte>(v & 0xffu),
                static_cast<std::byte>((v >> 8u) & 0xffu),
                static_cast<std::byte>((v >> 16u) & 0xffu),
                static_cast<std::byte>((v >> 24u) & 0xffu)};
            (void)invocation.memory().write(GuestPtr{dispatcher->struct_ptr + 0x04}, word);
        }
    }
    invocation.set_result_u32(dispatcher->event_loop_handle);
    return Result<void>::success();
}

Result<void> GuiService::view_set_previous_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "previous args"));
    if(auto view = resolve_view(handle.value())) {
        view->previous_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_custom_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "custom args"));
    if(auto view = resolve_view(handle.value())) {
        view->custom_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_update_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "update args"));
    if(auto view = resolve_view(handle.value())) {
        view->update_callback = callback.value();
        view->update_callback_context = context ? context.value() : 0;
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_enter_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "enter args"));
    auto view = resolve_view(handle.value());
    if(view) {
        view->enter_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_set_exit_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "exit args"));
    auto view = resolve_view(handle.value());
    if(view) {
        view->exit_callback = callback.value();
        sync_view_struct(*view, invocation);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
