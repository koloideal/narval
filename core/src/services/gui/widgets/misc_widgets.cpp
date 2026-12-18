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


Result<void> GuiService::empty_screen_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<EmptyScreenObject>()));
    return Result<void>::success();
}

Result<void> GuiService::empty_screen_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::empty_screen_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 16;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::widget_add_text_box_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 4;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto w = arg(invocation, 3); auto h = arg(invocation, 4);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(w) element.w = static_cast<std::int32_t>(w.value());
    if(h) element.h = static_cast<std::int32_t>(h.value());
    auto h_align = arg(invocation, 5);
    auto v_align = arg(invocation, 6);
    if(h_align) element.h_align = h_align.value();
    if(v_align) element.v_align = v_align.value();
    auto strip = arg(invocation, 8);
    element.aux2 = (strip && strip.value() != 0) ? 1 : 0;
    auto text_ptr = arg(invocation, 7);
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_icon_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 7;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto icon = arg(invocation, 3);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(icon) {
        element.icon_ptr = icon.value();
        element.icon = decode_icon_frame(invocation.memory(), icon.value(), 0);
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::optional<GuiService::DecodedIcon> GuiService::decode_builtin_icon(const char* name) {
    static std::map<std::string, std::optional<GuiService::DecodedIcon>> cache;
    if(auto it = cache.find(name); it != cache.end()) return it->second;

    std::optional<GuiService::DecodedIcon> result;
    if(const FirmwareIconData* icon = firmware_icon_find(name)) {
        const std::uint8_t* frame = icon->data + icon->frame_offsets[0];
        const std::size_t row_bytes = (icon->width + 7u) / 8u;
        const std::size_t data_size = row_bytes * icon->height;

        GuiService::DecodedIcon decoded;
        decoded.width = icon->width;
        decoded.height = icon->height;
        if(frame[0] != 0) {
            const std::uint32_t compressed_size =
                static_cast<std::uint32_t>(frame[2]) | (static_cast<std::uint32_t>(frame[3]) << 8u);
            HeatshrinkDecoder decoder(frame + 4, compressed_size);
            decoded.bits = decoder.decode(data_size);
        } else {
            decoded.bits.assign(frame + 1, frame + 1 + data_size);
        }
        if(decoded.bits.size() >= data_size) result = std::move(decoded);
    }
    cache.emplace(name, result);
    return result;
}

void GuiService::draw_loading_host() {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    static const char* frames[] = {"|", "/", "-", "\\"};
    static std::uint32_t frame = 0;
    frame = (frame + 1) % 4;
    draw_text(canvas, 60, 28, frames[frame]);
}

Result<void> GuiService::loading_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<LoadingObject>()));
    return Result<void>::success();
}

Result<void> GuiService::loading_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::loading_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 9;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

} // namespace narval
