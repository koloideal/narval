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


void GuiService::draw_widget_host(WidgetObject& widget) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;

    for(const auto& element : widget.elements) {
        switch(element.kind) {
        case 1: // rect
            if(element.aux2 != 0) {
                fill_rect(canvas, element.x, element.y, element.w, element.h, true);
            } else {
                fill_rect(canvas, element.x, element.y, element.w, 1, true);
                fill_rect(canvas, element.x, element.y + element.h - 1, element.w, 1, true);
                fill_rect(canvas, element.x, element.y, 1, element.h, true);
                fill_rect(canvas, element.x + element.w - 1, element.y, 1, element.h, true);
            }
            break;
        case 3: { // string — single line, canvas_draw_str_aligned semantics
            const std::uint32_t saved_font = canvas.font;
            canvas.font = element.font_kind;
            const u8g2::Font font = active_font(canvas);
            std::int32_t x = element.x;
            const std::int32_t width = font.utf8_width(element.text);
            if(element.h_align == 1) {
                x -= width;
            } else if(element.h_align == 4) {
                x -= width / 2;
            }
            std::int32_t baseline = element.y;
            if(element.v_align == 2) {
                baseline += font.ascent();
            } else if(element.v_align == 4) {
                baseline += font.ascent() / 2;
            }
            draw_text(canvas, x, baseline, element.text);
            canvas.font = saved_font;
            break;
        }
        case 8: { // string multiline — elements_multiline_text_aligned
            const std::uint32_t saved_font = canvas.font;
            canvas.font = element.font_kind;
            draw_aligned_multiline_host(canvas, element.text, element.x, element.y,
                element.h_align, element.v_align);
            canvas.font = saved_font;
            break;
        }
        case 4: { // text box — firmware routes through elements_text_box
            draw_elements_text_box_host(canvas, element.x, element.y, element.w, element.h,
                element.h_align, element.v_align, element.text, element.aux2 != 0);
            break;
        }
        case 6: { // text scroll
            const std::uint32_t saved_font = canvas.font;
            canvas.font = 1;
            const u8g2::Font font = active_font(canvas);
            std::string remaining = element.text;
            std::int32_t line_y = element.y + font.ascent();
            const std::int32_t max_width = element.w > 0 ? element.w : 128 - element.x;
            const std::int32_t font_height = font.ascent() - font.descent();
            while(!remaining.empty()) {
                std::size_t fit = remaining.size();
                while(fit > 0 && font.utf8_width(remaining.substr(0, fit)) > max_width) --fit;
                if(fit == 0) fit = 1;
                draw_text(canvas, element.x, line_y, remaining.substr(0, fit));
                remaining = remaining.size() > fit ? remaining.substr(fit) : "";
                line_y += font_height;
                if(remaining.empty()) break;
                if(element.h > 0 && line_y >= element.y + element.h) break;
            }
            canvas.font = saved_font;
            break;
        }
        case 5: { // button — firmware routes these through elements_button_*
            // Guest passes firmware GuiButtonType (Left=0, Center=1, Right=2);
            // the helper takes 0=left, 1=right, 2=center.
            const std::uint32_t kind = element.aux == 0 ? 0 : element.aux == 1 ? 2 : 1;
            const std::uint32_t saved_font = canvas.font;
            canvas.font = 1;
            draw_elements_button_host(canvas, element.text, kind);
            canvas.font = saved_font;
            break;
        }
        case 7: // icon — decoded eagerly when the element was added
            if(element.icon) {
                paint_icon(canvas, element.x, element.y, *element.icon);
            }
            break;
        case 9: // line — firmware routes through canvas_draw_line
            draw_line(canvas, element.x, element.y, element.w, element.h);
            break;
        case 10: // circle — canvas_draw_circle/disc at (x, y) with radius
            draw_circle_impl(canvas, element.x, element.y,
                static_cast<std::int32_t>(element.aux), element.aux2 != 0);
            break;
        default:
            break;
        }
    }
}

bool GuiService::handle_widget_input_host(WidgetObject& widget, InputKey key, InputType type) {
    if(type != InputType::Short && type != InputType::Repeat) return false;
    // Button elements map directly onto their named hardware key.
    for(const auto& element : widget.elements) {
        if(element.kind != 5 || element.callback == 0) continue;
        const bool matches =
            (element.aux == 0 && key == InputKey::Left) ||
            (element.aux == 1 && key == InputKey::Right) ||
            (element.aux == 2 && key == InputKey::Ok);
        if(!matches) continue;
        // ButtonCallback(GuiButtonType result, InputType type, void* context).
        GuestWorkItem work;
        work.function = GuestPtr{element.callback};
        work.args = {element.aux, static_cast<std::uint32_t>(type), element.context, 0};
        work.arg_count = 3;
        work.debug_name = "widget-button";
        work_queue_->push(std::move(work));
        return true;
    }
    return false;
}

Result<void> GuiService::widget_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<WidgetObject>()));
    return Result<void>::success();
}

Result<void> GuiService::widget_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_reset(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    widget->elements.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_get_view(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    auto view = std::make_shared<ViewObject>();
    view->host_widget_handle = handle.value();
    view->host_widget_kind = 2;
    invocation.set_result_u32(publish_view(view, invocation));
    return Result<void>::success();
}

Result<void> GuiService::widget_add_rect_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 1;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto w = arg(invocation, 3); auto h = arg(invocation, 4);
    auto radius = arg(invocation, 5); auto fill = arg(invocation, 6);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(w) element.w = static_cast<std::int32_t>(w.value());
    if(h) element.h = static_cast<std::int32_t>(h.value());
    if(radius) element.aux = radius.value();
    if(fill) element.aux2 = fill.value();
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_string_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 3;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    // Firmware: (widget, x, y, horizontal, vertical, font, text).
    if(auto h = arg(invocation, 3)) element.h_align = h.value();
    if(auto v = arg(invocation, 4)) element.v_align = v.value();
    if(auto f = arg(invocation, 5)) element.font_kind = f.value();
    auto text_ptr = arg(invocation, 6);
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_string_multiline_element(ApiInvocation& invocation) {
    // Same parameter layout as the single-line variant; kind 8 marks the
    // wrapped multiline draw path (firmware elements_multiline_text_aligned).
    auto result = widget_add_string_element(invocation);
    auto handle = arg(invocation, 0);
    if(result && handle) {
        auto widget = handles_->get<WidgetObject>(handle.value());
        if(widget && !widget->elements.empty()) {
            widget->elements.back().kind = 8;
        }
    }
    return result;
}

Result<void> GuiService::widget_add_button_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 5;
    auto type = arg(invocation, 1);
    auto text_ptr = arg(invocation, 2);
    auto callback = arg(invocation, 3);
    auto context = arg(invocation, 4);
    if(type) element.aux = type.value();
    if(callback) element.callback = callback.value();
    if(context) element.context = context.value();
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_text_scroll_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    WidgetElement element;
    element.kind = 6;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto w = arg(invocation, 3); auto h = arg(invocation, 4);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(w) element.w = static_cast<std::int32_t>(w.value());
    if(h) element.h = static_cast<std::int32_t>(h.value());
    auto text_ptr = arg(invocation, 5);
    if(text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) element.text = std::move(text.value());
    }
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_line_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    // Firmware: (widget, x1, y1, x2, y2) — kind 9, drawn as canvas_draw_line.
    WidgetElement element;
    element.kind = 9;
    auto x1 = arg(invocation, 1); auto y1 = arg(invocation, 2);
    auto x2 = arg(invocation, 3); auto y2 = arg(invocation, 4);
    if(x1) element.x = static_cast<std::int32_t>(x1.value());
    if(y1) element.y = static_cast<std::int32_t>(y1.value());
    if(x2) element.w = static_cast<std::int32_t>(x2.value());
    if(y2) element.h = static_cast<std::int32_t>(y2.value());
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::widget_add_circle_element(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto widget = handles_->get<WidgetObject>(handle.value());
    if(!widget) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid widget"));
    // Firmware: (widget, x, y, radius, fill) — kind 10.
    WidgetElement element;
    element.kind = 10;
    auto x = arg(invocation, 1); auto y = arg(invocation, 2);
    auto radius = arg(invocation, 3); auto fill = arg(invocation, 4);
    if(x) element.x = static_cast<std::int32_t>(x.value());
    if(y) element.y = static_cast<std::int32_t>(y.value());
    if(radius) element.aux = radius.value();
    if(fill) element.aux2 = fill.value();
    widget->elements.push_back(std::move(element));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_aligned_multiline_host(CanvasObject& canvas, const std::string& content,
    std::int32_t x, std::int32_t y, std::uint32_t horizontal, std::uint32_t vertical) {
    // Port of elements_multiline_text_aligned: lines wrap at the width the
    // horizontal alignment leaves available, vertical alignment shifts the
    // first baseline, and each line is positioned per canvas_draw_str_aligned.
    if(content.empty()) return;
    const u8g2::Font font = active_font(canvas);
    const std::int32_t font_height = font.ascent() - font.descent();
    std::int32_t px_left = 0;
    if(horizontal == 4) { // AlignCenter
        px_left = x > 64 ? (128 - x) * 2 : x * 2;
    } else if(horizontal == 1) { // AlignRight
        px_left = x;
    } else {
        px_left = 128 - x;
    }
    if(px_left < 8) px_left = 8;

    std::vector<std::string> lines;
    std::string remaining = content;
    while(!remaining.empty()) {
        const std::size_t newline = remaining.find('\n');
        const std::string segment = remaining.substr(0, newline);
        std::int32_t width = font.utf8_width(segment);
        std::size_t fit = segment.size();
        while(fit > 0 && width > px_left) {
            --fit;
            width = font.utf8_width(segment.substr(0, fit));
        }
        if(fit == 0 && !segment.empty()) fit = 1;
        lines.push_back(segment.substr(0, fit));
        if(newline != std::string::npos && newline <= fit) {
            remaining = remaining.substr(newline + 1);
        } else {
            remaining = remaining.size() > fit ? remaining.substr(fit) : "";
        }
    }

    std::int32_t line_y = y;
    if(vertical == 3) { // AlignBottom
        line_y -= font_height * static_cast<std::int32_t>(lines.size() - 1);
    } else if(vertical == 4) { // AlignCenter
        line_y -= font_height * static_cast<std::int32_t>(lines.size() - 1) / 2;
    }
    for(const std::string& line : lines) {
        std::int32_t line_x = x;
        const std::int32_t width = font.utf8_width(line);
        if(horizontal == 1) {
            line_x -= width;
        } else if(horizontal == 4) {
            line_x -= width / 2;
        }
        std::int32_t baseline = line_y;
        if(vertical == 2) { // AlignTop
            baseline += font.ascent();
        } else if(vertical == 4) {
            baseline += font.ascent() / 2;
        }
        draw_text(canvas, line_x, baseline, line);
        line_y += font_height;
        if(line_y > 64) break;
    }
}

void GuiService::draw_elements_button_host(CanvasObject& canvas, const std::string& label, std::uint32_t kind) {
    // Port of firmware elements_button_left/center/right: 12px black boxes
    // bottom-anchored at row 52, inverted text on baseline y-3, arrow icons
    // extracted byte-exact from firmware assets; the right button trails its
    // icon. kind: 0=left, 1=right, other=center (GuiButtonType ordering).
    static constexpr std::uint8_t button_left_icon[4] = {0x08, 0x1c, 0x3e, 0x7f};
    static constexpr std::uint8_t button_center_icon[7] = {0x1c, 0x22, 0x5d, 0x5d, 0x5d, 0x22, 0x1c};
    static constexpr std::uint8_t button_right_icon[4] = {0x7f, 0x3e, 0x1c, 0x08};

    const std::uint8_t* icon = button_center_icon;
    std::int32_t icon_width = 7;
    bool icon_first = true;
    if(kind == 0) {
        icon = button_left_icon;
        icon_width = 4;
    } else if(kind == 1) {
        icon = button_right_icon;
        icon_width = 4;
        icon_first = false;
    }

    const u8g2::Font font = active_font(canvas);
    constexpr std::int32_t button_height = 12;
    constexpr std::int32_t vertical_offset = 3;
    constexpr std::int32_t y_bottom = 64;
    const std::int32_t horizontal_offset = (kind != 0 && kind != 1) ? 1 : 3;
    const std::int32_t icon_width_with_offset = icon_width + 3;
    const std::int32_t string_width = font.utf8_width(label);
    const std::int32_t button_width = string_width + horizontal_offset * 2 + icon_width_with_offset;

    std::int32_t box_x = 0;
    if(kind == 0) {
        box_x = 0;
    } else if(kind == 1) {
        box_x = 128 - button_width;
    } else {
        box_x = (128 - button_width) / 2;
    }

    fill_rect(canvas, box_x, y_bottom - button_height, button_width, button_height, true);
    canvas.color = 0;
    const std::int32_t icon_y = y_bottom - 7 - vertical_offset;
    if(icon_first) {
        for(std::int32_t xx = 0; xx < icon_width; ++xx) {
            for(std::int32_t yy = 0; yy < 7; ++yy) {
                if((icon[xx] >> yy) & 1u) set_canvas_pixel(canvas, box_x + horizontal_offset + xx, icon_y + yy);
            }
        }
        draw_text(canvas, box_x + horizontal_offset + icon_width_with_offset,
                  y_bottom - vertical_offset, label);
    } else {
        draw_text(canvas, box_x + horizontal_offset, y_bottom - vertical_offset, label);
        const std::int32_t ix = box_x + button_width - horizontal_offset - icon_width;
        for(std::int32_t xx = 0; xx < icon_width; ++xx) {
            for(std::int32_t yy = 0; yy < 7; ++yy) {
                if((icon[xx] >> yy) & 1u) set_canvas_pixel(canvas, ix + xx, icon_y + yy);
            }
        }
    }
    canvas.color = 1;
}

} // namespace narval
