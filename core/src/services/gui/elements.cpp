#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <narval/services/gui_service.h>

#include <narval/services/furi_service.h>
#include <narval/storage/virtual_filesystem.h>

#include <narval/application/fap_image_loader.h>
#include <narval/services/firmware_assets.h>

#include <algorithm>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <narval/services/u8g2_font.h>
#include <utility>


/** Elements module: text box, string fit — the elements.c seam. */
#include "gui_internal.h"

namespace narval {
Result<void> GuiService::elements_string_fit_width(ApiInvocation& invocation) {
    // (canvas, FuriString*, width_px) — trims the string with an ellipsis
    // until it fits. String reads go through the FuriService reader/writer.
    auto string_handle = arg(invocation, 1);
    auto width = arg(invocation, 2);
    if(!string_handle || !width) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "fit width args"));
    }
    if(!string_reader_ || !string_writer_) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string text = string_reader_(string_handle.value(), invocation.memory());
    CanvasObject canvas;
    canvas.color = 1;
    constexpr std::uint32_t char_width = 6;
    auto fits = [&](const std::string& s) {
        return s.size() * char_width <= width.value();
    };
    if(!fits(text)) {
        while(!text.empty() && !fits(text + "...")) text.pop_back();
        text += "...";
        (void)string_writer_(string_handle.value(), text, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_text_box(ApiInvocation& invocation) {
    // (canvas, x, y, w, h, halign, valign, text, strip_to_dots)
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    auto text_ptr = arg(invocation, 7);
    if(!x || !y || !w || !h || !text_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text box args"));
    }
    std::string text;
    if(text_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(read) text = std::move(read.value());
    }
    // Frame border like the firmware text box element.
    for(std::uint32_t xx = x.value(); xx < x.value() + w.value(); ++xx) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(xx), static_cast<std::int32_t>(y.value()));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(xx),
            static_cast<std::int32_t>(y.value() + h.value()) - 1);
    }
    for(std::uint32_t yy = y.value(); yy < y.value() + h.value(); ++yy) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(yy));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w.value()) - 1,
            static_cast<std::int32_t>(yy));
    }
    std::int32_t yy = static_cast<std::int32_t>(y.value()) + 10;
    const std::int32_t bottom = static_cast<std::int32_t>(y.value() + h.value()) - 2;
    const std::uint32_t max_chars = w.value() > 10 ? (w.value() - 8) / 6 : 1;
    std::string line;
    for(char c : text) {
        if(c == '\n' || line.size() >= max_chars) {
            if(yy > bottom) break;
            draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()) + 4, yy, line);
            yy += 10;
            line.clear();
            if(c == '\n') continue;
        }
        if(c != '\n') line += c;
    }
    if(!line.empty() && yy <= bottom) {
        draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()) + 4, yy, line);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::draw_button_element(ApiInvocation& invocation, int alignment) {
    // Exported firmware elements_button_left/center/right — guests drawing
    // their own button bars (dialogs, custom views) depend on these; they
    // used to silently render nothing at all.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto text_ptr = invocation.arg32(1);
    if(!text_ptr) return Result<void>::failure(text_ptr.error());
    std::string text;
    if(text_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(read) text = std::move(read.value());
    }
    // The call sites pass firmware ordering (left 0, center 2, right 1);
    // the host helper reads 0=left, 1=right, anything-else=center, so the
    // value passes through unchanged.
    draw_elements_button_host(*canvas.value(), text, static_cast<std::uint32_t>(alignment));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_button_center(ApiInvocation& invocation) {
    return draw_button_element(invocation, 2);
}

Result<void> GuiService::elements_button_left(ApiInvocation& invocation) {
    return draw_button_element(invocation, 0);
}

Result<void> GuiService::elements_button_right(ApiInvocation& invocation) {
    return draw_button_element(invocation, 1);
}

Result<void> GuiService::elements_multiline_text_aligned(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto horizontal = arg(invocation, 3);
    if(!horizontal) return Result<void>::failure(horizontal.error());
    auto vertical = arg(invocation, 4);
    if(!vertical) return Result<void>::failure(vertical.error());
    auto ptr = arg(invocation, 5);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    if(text.value().empty()) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    const u8g2::Font font = active_font(*canvas.value());
    const std::int32_t font_height = font.ascent() - font.descent();
    auto lines = elements_wrap_lines_measured(
        text.value(), static_cast<std::int32_t>(x.value()), horizontal.value(),
        [&](const std::string& s) { return font.utf8_width(s); });
    std::int32_t yy = static_cast<std::int32_t>(y.value());
    const std::int32_t count = static_cast<std::int32_t>(lines.size());
    if(vertical.value() == 3) {
        yy -= font_height * (count - 1);
    } else if(vertical.value() == 4) {
        yy -= (font_height * (count - 1)) / 2;
    }

    for(const auto& line : lines) {
        draw_aligned_line(
            *canvas.value(),
            static_cast<std::int32_t>(x.value()),
            yy,
            horizontal.value(),
            vertical.value(),
            line);
        yy += font_height;
        if(yy > elements_canvas_height) break;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_multiline_text(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto ptr = arg(invocation, 3);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());

    std::int32_t yy = static_cast<std::int32_t>(y.value());
    std::string current;
    auto flush = [&]() {
        draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()), yy, current);
        yy += elements_font_height;
        current.clear();
    };
    for(char c : text.value()) {
        if(c == '\n') {
            flush();
        } else {
            current += c;
        }
    }
    if(!current.empty()) flush();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_slightly_rounded_box(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "box args"));
    }
    fill_rect(
        *canvas.value(),
        static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()),
        w.value(),
        h.value(),
        true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_slightly_rounded_frame(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "frame args"));
    }
    fill_rect(
        *canvas.value(),
        static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()),
        w.value(),
        h.value(),
        false);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_scrollbar_pos(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_scrollbar(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto pos = arg(invocation, 1);
    auto total = arg(invocation, 2);
    if(!pos || !total || total.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    draw_scrollbar(*canvas.value(), pos.value(), total.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_frame(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "frame args"));
    // elements_frame: 2px-thick rounded frame.
    for(std::uint32_t i = 0; i < 2; ++i) {
        fill_rect_rounded(*canvas.value(),
            static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(i),
            static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(i),
            w.value() - i * 2, 1, 0);
        fill_rect_rounded(*canvas.value(),
            static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(i),
            static_cast<std::int32_t>(y.value() + h.value()) - 1 - static_cast<std::int32_t>(i),
            w.value() - i * 2, 1, 0);
        for(std::uint32_t yy = 0; yy < h.value() - i * 2; ++yy) {
            set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(i),
                static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(i + yy));
            set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w.value()) - 1 - static_cast<std::int32_t>(i),
                static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(i + yy));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_progress_bar(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto width = arg(invocation, 3);
    auto progress_bits = arg(invocation, 4);
    if(!x || !y || !width) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "progress args"));
    }
    const float progress = std::bit_cast<float>(invocation.cpu().s[0]);
    (void)progress_bits;
    const std::uint32_t w = width.value();
    const std::uint32_t fill = static_cast<std::uint32_t>(
        progress * static_cast<float>(w) / 100.f + 0.5f);
    // Firmware look: rounded track with inner progress fill.
    for(std::uint32_t xx = 0; xx < w; ++xx) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value()));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + 8));
    }
    for(std::uint32_t yy = 0; yy < 9; ++yy) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value() + yy));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w) - 1, static_cast<std::int32_t>(y.value() + yy));
    }
    for(std::uint32_t xx = 1; xx + 1 < w && xx <= fill; ++xx) {
        for(std::uint32_t yy = 1; yy < 8; ++yy) {
            set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + yy));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_progress_bar_with_text(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto width = arg(invocation, 3);
    // progress arrives in s0 (hard-float); text is the first stack argument.
    auto text_ptr = arg(invocation, 4);
    if(!x || !y || !width || !text_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "progress+text args"));
    }
    const std::uint32_t label_h = 9;
    if(text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) {
            canvas.value()->font = 1;
            draw_aligned_line(*canvas.value(),
                static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(width.value()) / 2,
                static_cast<std::int32_t>(y.value()) + 8, 4 /*AlignCenter*/, 3 /*AlignBottom*/, text.value());
        }
    }
    // Draw the bar below the label.
    auto local = *canvas.value();
    const float progress = std::bit_cast<float>(invocation.cpu().s[0]);
    const std::uint32_t w = width.value();
    const std::uint32_t fill = static_cast<std::uint32_t>(progress * static_cast<float>(w) / 100.f + 0.5f);
    for(std::uint32_t xx = 0; xx < w; ++xx) {
        set_canvas_pixel(local, static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(label_h));
        set_canvas_pixel(local, static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + label_h + 8));
    }
    for(std::uint32_t xx = 1; xx + 1 < w && xx <= fill; ++xx) {
        for(std::uint32_t yy = 1; yy < 8; ++yy) {
            set_canvas_pixel(local, static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + label_h + yy));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_bubble(ApiInvocation& invocation) {
    // Rounded bubble frame; firmware draws a 3px-rounded box.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    if(!x || !y || !w || !h) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "bubble args"));
    // Frame outline (hollow rounded rect).
    for(std::uint32_t xx = 0; xx < w.value(); ++xx) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value()));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + xx), static_cast<std::int32_t>(y.value() + h.value()) - 1);
    }
    for(std::uint32_t yy = 0; yy < h.value(); ++yy) {
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value() + yy));
        set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value() + w.value()) - 1, static_cast<std::int32_t>(y.value() + yy));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_bubble_str(ApiInvocation& invocation) {
    // Bubble + centered string inside.
    auto bubble = elements_bubble(invocation);
    if(!bubble) return bubble;
    auto canvas = canvas_from(invocation);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    auto text_ptr = arg(invocation, 5);
    if(canvas && w && h && text_ptr && text_ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(text) {
            canvas.value()->font = 1;
            draw_aligned_line(*canvas.value(),
                static_cast<std::int32_t>(arg(invocation, 1).value()) + static_cast<std::int32_t>(w.value()) / 2,
                static_cast<std::int32_t>(arg(invocation, 2).value()) + static_cast<std::int32_t>(h.value()) / 2 + 4,
                4 /*AlignCenter*/, 3 /*AlignBottom*/, text.value());
        }
    }
    return Result<void>::success();
}

Result<void> GuiService::elements_scrollable_text_line(ApiInvocation& invocation) {
    // (canvas, x, y, width, FuriString* string, size_t scroll)
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto width = arg(invocation, 3);
    auto string_handle = arg(invocation, 4);
    auto scroll = arg(invocation, 5);
    if(!x || !y || !width || !string_handle || !scroll) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "scrollable line args"));
    }
    if(string_reader_ && string_handle.value() != 0) {
        const std::string full = string_reader_(string_handle.value(), invocation.memory());
        // Firmware clips to width and rotates by scroll when the line overflows.
        const std::uint32_t max_chars = width.value() / 6;
        std::string shown = full;
        if(shown.size() > max_chars && scroll.value() < shown.size()) {
            shown = shown.substr(scroll.value());
        }
        if(shown.size() > max_chars) shown.resize(max_chars);
        canvas.value()->font = 1;
        const bool centered =
            std::string(invocation.placement().name) == "elements_scrollable_text_line_centered";
        draw_aligned_line(*canvas.value(),
            centered ? static_cast<std::int32_t>(x.value() + width.value() / 2)
                     : static_cast<std::int32_t>(x.value()),
            static_cast<std::int32_t>(y.value()),
            centered ? 4u : 0u, 0u, shown);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
