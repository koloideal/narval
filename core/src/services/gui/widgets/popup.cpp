// Widget module — mechanical depth-aware split of the former
// monolithic widgets.cpp; class unchanged, behavior identical.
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
#include <map>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/gui/u8g2_font.h>
#include <utility>
#include "../gui_internal.h"
#include "widgets_internal.h"

namespace narval {


std::uint32_t GuiService::resolve_popup_handle(std::uint32_t value) {
    if(handles_->get<PopupObject>(value)) return value;
    // Same embedded-struct pattern as submenu: firmware-internal apps embed
    // `struct Popup` in the app struct and pass the raw guest pointer.
    if(value >= 0x20000000u && value < 0x40000000u) {
        auto it = embedded_popup_map_.find(value);
        if(it != embedded_popup_map_.end()) return it->second;
        const std::uint32_t handle = handles_->insert(std::make_shared<PopupObject>());
        embedded_popup_map_[value] = handle;
        return handle;
    }
    return value;
}

void GuiService::draw_popup_host(PopupObject& popup) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    // Firmware popup_view_draw_callback: the header renders in FontPrimary,
    // the body text in FontSecondary — the body font is dramatically
    // narrower, and several firmware layouts (the NFC hold-card screen
    // among them) only fit their intended width because of it.
    if(popup.icon) {
        paint_icon(canvas, popup.icon_x, popup.icon_y, *popup.icon);
    }
    canvas.font = 0; // FontPrimary
    draw_aligned_multiline_host(canvas, popup.header, static_cast<std::int32_t>(popup.header_x),
        static_cast<std::int32_t>(popup.header_y), popup.header_h_align, popup.header_v_align);
    canvas.font = 1; // FontSecondary
    draw_aligned_multiline_host(canvas, popup.text, static_cast<std::int32_t>(popup.text_x),
        static_cast<std::int32_t>(popup.text_y), popup.text_h_align, popup.text_v_align);
    canvas.font = 0;
}

bool GuiService::handle_popup_key(PopupObject& popup) {
    if(popup.callback == 0) return false;
    GuestWorkItem work;
    work.function = GuestPtr{popup.callback};
    work.args = {popup.context, 0, 0, 0};
    work.arg_count = 1;
    work.debug_name = "popup-key";
    work_queue_->push(std::move(work));
    return true;
}

Result<void> GuiService::popup_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<PopupObject>()));
    return Result<void>::success();
}

Result<void> GuiService::popup_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    const std::uint32_t resolved = resolve_popup_handle(handle.value());
    embedded_popup_map_.erase(handle.value());
    handles_->remove(resolved);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) {
        popup->header.clear();
        popup->text.clear();
        popup->callback = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 6;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::popup_set_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    if(!handle || !callback) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "callback args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) popup->callback = callback.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_context(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto context = arg(invocation, 1);
    if(!handle || !context) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "context args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) popup->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_header(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    auto x = arg(invocation, 2);
    auto y = arg(invocation, 3);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "header args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    popup->header.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) popup->header = std::move(text.value());
    }
    if(x) popup->header_x = x.value();
    if(y) popup->header_y = y.value();
    if(auto h = arg(invocation, 4)) popup->header_h_align = h.value();
    if(auto v = arg(invocation, 5)) popup->header_v_align = v.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_text(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto ptr = arg(invocation, 1);
    auto x = arg(invocation, 2);
    auto y = arg(invocation, 3);
    if(!handle || !ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text args"));
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(!popup) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid popup"));
    popup->text.clear();
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(text) popup->text = std::move(text.value());
    }
    if(x) popup->text_x = x.value();
    if(y) popup->text_y = y.value();
    if(auto h = arg(invocation, 4)) popup->text_h_align = h.value();
    if(auto v = arg(invocation, 5)) popup->text_v_align = v.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_icon(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto popup = handles_->get<PopupObject>(resolve_popup_handle(handle.value()));
    if(popup) {
        auto x = arg(invocation, 1);
        auto y = arg(invocation, 2);
        auto icon = arg(invocation, 3);
        if(x) popup->icon_x = static_cast<std::int32_t>(x.value());
        if(y) popup->icon_y = static_cast<std::int32_t>(y.value());
        if(icon) {
            popup->icon_ptr = icon.value();
            popup->icon = decode_icon_frame(invocation.memory(), icon.value(), 0);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_set_timeout(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_enable_timeout(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::popup_disable_timeout(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
