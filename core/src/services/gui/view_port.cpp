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


/** Direct viewport module: view_port lifecycle, gui layer attach, canvas commit, framebuffer callbacks — the view_port.c seam. */
#include "gui_internal.h"

namespace narval {
Result<std::shared_ptr<GuiService::ViewPortObject>> GuiService::view_port_from(ApiInvocation& invocation, std::size_t index) {
    auto handle = arg(invocation, index);
    if(!handle) return Result<std::shared_ptr<ViewPortObject>>::failure(handle.error());
    auto view_port = handles_->get<ViewPortObject>(handle.value());
    if(view_port == nullptr) {
        return Result<std::shared_ptr<ViewPortObject>>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view port handle"));
    }
    return Result<std::shared_ptr<ViewPortObject>>::success(view_port);
}

Result<void> GuiService::view_port_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ViewPortObject>()));
    return Result<void>::success();
}

Result<void> GuiService::view_port_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_set_orientation(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto orientation = arg(invocation, 1);
    if(!orientation) return Result<void>::failure(orientation.error());
    view_port.value()->orientation = orientation.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_draw_callback_set(ApiInvocation& invocation) {
    auto raw = arg(invocation, 0);
    if(!raw) return Result<void>::failure(raw.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    // Dispatcher-internal viewport structs arrive as guest pointers, not
    // handles: the call installs the app's hook on the dispatcher.
    auto internal = dispatcher_view_port_map_.find(raw.value());
    if(internal != dispatcher_view_port_map_.end()) {
        auto dispatcher = resolve_dispatcher(internal->second);
        if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view port"));
        dispatcher->vp_draw_callback = callback.value();
        dispatcher->vp_draw_context = context.value();
        dispatcher->redraw_pending = true;
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    view_port.value()->draw_callback = callback.value();
    view_port.value()->draw_context = context.value();
    // Applications frequently attach the viewport before installing the draw
    // callback, and the firmware gui thread repaints continuously once
    // anything requests it; without a nudge here the first frame only appears
    // after the app's first explicit update, which timer-driven apps may
    // defer arbitrarily long.
    if(raw) enqueue_view_port_draw(raw.value(), view_port.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_input_callback_set(ApiInvocation& invocation) {
    auto raw = arg(invocation, 0);
    if(!raw) return Result<void>::failure(raw.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    auto internal = dispatcher_view_port_map_.find(raw.value());
    if(internal != dispatcher_view_port_map_.end()) {
        auto dispatcher = resolve_dispatcher(internal->second);
        if(!dispatcher) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid view port"));
        dispatcher->vp_input_callback = callback.value();
        dispatcher->vp_input_context = context.value();
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    view_port.value()->input_callback = callback.value();
    view_port.value()->input_context = context.value();
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    active_input_viewport_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_enabled_set(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto enabled = arg(invocation, 1);
    if(!enabled) return Result<void>::failure(enabled.error());
    view_port.value()->enabled = enabled.value() != 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_is_enabled(ApiInvocation& invocation) {
    // applications/services/gui/view_port.c truth: reads the is_enabled flag
    // under the viewport mutex — here a plain field read.
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    invocation.set_result_u32(view_port.value()->enabled ? 1u : 0u);
    return Result<void>::success();
}

void GuiService::enqueue_view_port_draw(
    std::uint32_t handle,
    const std::shared_ptr<ViewPortObject>& view_port) {
    if(!view_port->enabled || view_port->draw_callback == 0) return;
    if(std::none_of(attached_view_ports_.begin(), attached_view_ports_.end(),
        [handle](const auto& e) { return e.second == handle; })) {
        attached_view_ports_.emplace_back(view_port->layer, handle);
        std::stable_sort(attached_view_ports_.begin(), attached_view_ports_.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    gui_pass_requested_ = true;
}

Result<void> GuiService::view_port_update(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto handle = arg(invocation, 0);
    enqueue_view_port_draw(handle ? handle.value() : 0, view_port.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_add_view_port(ApiInvocation& invocation) {
    // Firmware semantics: attaching a viewport to the gui requests a redraw,
    // which is how direct-viewport applications paint their first frame
    // without ever calling view_port_update.
    auto view_port = view_port_from(invocation, 1);
    if(view_port) {
        view_port.value()->enabled = true;
        auto handle = arg(invocation, 1);
        auto layer = arg(invocation, 2);
        view_port.value()->layer = layer ? layer.value() : 0;
        enqueue_view_port_draw(handle ? handle.value() : 0, view_port.value());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_remove_view_port(ApiInvocation& invocation) {
    auto handle = arg(invocation, 1);
    if(handle) {
        std::erase_if(attached_view_ports_,
            [h = handle.value()](const auto& e) { return e.second == h; });
    }
    auto view_port = view_port_from(invocation, 1);
    if(view_port) view_port.value()->enabled = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_commit(ApiInvocation& invocation) {
    if(canvas_struct_.value != 0 || guest_buffer_active_) {
        // Merge guest-side raw framebuffer writes (mirror or a swapped
        // canvas->fb buffer), then republish so the next frame starts from
        // a consistent mirror.
        merge_framebuffer_source(invocation.memory());
        sync_guest_canvas_buffer(invocation.memory(), true);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::direct_draw_acquire(ApiInvocation& invocation) {
    // Firmware hands the app the compositor's own canvas. Return the
    // materialized struct so firmware-internal consumers can read the u8g2
    // framebuffer pointer at +0x34 while canvas_* callers resolve it back to
    // the compositor canvas via canvas_from.
    direct_draw_handle_ = canvas_arg();
    invocation.set_result_u32(direct_draw_handle_);
    return Result<void>::success();
}

Result<void> GuiService::add_framebuffer_callback(ApiInvocation& invocation) {
    // gui_add_framebuffer_callback(Gui*, GuiCanvasFrameCallback cb,
    // void* context, int priority). Firmware invokes each registered
    // callback on the compositor canvas every frame — raw-blitting apps
    // (arduboy-family) do all rendering inside it.
    auto cb = arg(invocation, 1);
    auto ctx = arg(invocation, 2);
    if(cb && cb.value() != 0) {
        framebuffer_callbacks_.emplace_back(cb.value(), ctx ? ctx.value() : 0);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::remove_framebuffer_callback(ApiInvocation& invocation) {
    auto cb = arg(invocation, 1);
    if(cb) {
        std::erase_if(framebuffer_callbacks_,
            [cb](const auto& e) { return e.first == cb.value(); });
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::direct_draw_release(ApiInvocation& invocation) {
    if(direct_draw_handle_ != 0) {
        handles_->remove(direct_draw_handle_);
        direct_draw_handle_ = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dispatcher_view_port_draw_thunk(ApiInvocation& invocation) {
    // Firmware-internal view_dispatcher_draw_callback(canvas, context):
    // reached when a hooked viewport chains to the saved callback.
    auto context = arg(invocation, 1);
    if(context) {
        if(auto dispatcher = resolve_dispatcher(context.value())) {
            dispatch_current_view_draw(dispatcher);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::dispatcher_view_port_input_thunk(ApiInvocation& invocation) {
    // Firmware-internal view_dispatcher_input_callback(event, context):
    // pushes the event through the normal dispatcher input path.
    auto event_ptr = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(event_ptr && context) {
        auto bytes = invocation.memory().read(GuestPtr{event_ptr.value()}, 8);
        if(bytes && bytes.value().size() >= 6) {
            if(auto dispatcher = resolve_dispatcher(context.value())) {
                const auto key = static_cast<InputKey>(
                    static_cast<std::uint8_t>(bytes.value()[4]));
                const auto type = static_cast<InputType>(
                    static_cast<std::uint8_t>(bytes.value()[5]));
                (void)handle_dispatcher_input(dispatcher, key, type, invocation.memory());
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
