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
    // Firmware measures with the canvas's active font and reserves the
    // ellipsis width up front; the fixed 6px cell guess under-measured
    // every real font and clipped strings far earlier than hardware does.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    const u8g2::Font font = active_font(*canvas.value());
    const std::int32_t limit = static_cast<std::int32_t>(width.value());
    if(font.utf8_width(text) > limit) {
        const std::int32_t budget = limit - font.utf8_width("...");
        while(!text.empty() && font.utf8_width(text) > budget) text.pop_back();
        text += "...";
        (void)string_writer_(string_handle.value(), text, invocation.memory());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::elements_text_box(ApiInvocation& invocation) {
    // Port of firmware elements_text_box: glyph-measured line filling with
    // the font-parameter table from canvas.c, escape markers for bold/mono/
    // inverse spans, the vertical distribution algorithm, and strip_to_dots
    // ellipsis on the final line. The previous implementation invented a
    // frame border firmware never draws and chopped lines at fixed cells.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto w = arg(invocation, 3);
    auto h = arg(invocation, 4);
    auto horizontal = arg(invocation, 5);
    auto vertical = arg(invocation, 6);
    auto text_ptr = arg(invocation, 7);
    auto strip = arg(invocation, 8);
    if(!x || !y || !w || !h || !text_ptr) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "text box args"));
    }
    std::string text;
    if(text_ptr.value() != 0) {
        auto read = read_guest_cstring(invocation.memory(), GuestPtr{text_ptr.value()});
        if(read) text = std::move(read.value());
    }
    const std::int32_t box_x = static_cast<std::int32_t>(x.value());
    const std::int32_t box_y = static_cast<std::int32_t>(y.value());
    const std::int32_t width = static_cast<std::int32_t>(w.value());
    const std::int32_t height = static_cast<std::int32_t>(h.value());
    const bool strip_to_dots = strip && strip.value() != 0;
    const std::uint32_t h_align = horizontal ? horizontal.value() : 0;
    const std::uint32_t v_align = vertical ? vertical.value() : 2;

    // canvas_font_params from firmware canvas.c, indexed by Font enum.
    struct FontParams { int leading_default, leading_min, height, descender; };
    static constexpr FontParams font_params[4] = {
        {12, 11, 8, 2},  // FontPrimary
        {11, 9, 7, 2},   // FontSecondary
        {11, 9, 7, 2},   // FontKeyboard
        {18, 16, 15, 0}, // FontBigNumbers
    };

    constexpr std::size_t max_lines = 7;
    struct Line {
        std::size_t start = 0;
        std::size_t len = 0;
        int leading_min = 0, leading_default = 0, height = 0, descender = 0;
        std::int32_t x = 0, y = 0;
    };
    Line lines[max_lines];

    bool bold = false, mono = false, inverse_present = false;
    std::uint32_t current_font = 1; // FontSecondary
    std::uint32_t prev_font = 1;
    canvas.value()->font = 1;

    int leading_min = font_params[1].leading_min;
    int leading_default = font_params[1].leading_default;
    int line_height = font_params[1].height;
    int line_descender = font_params[1].descender;
    std::int32_t line_width = 0;
    std::size_t line_len = 0;
    std::size_t line_start = 0;
    int total_height_min = 0, total_height_default = 0;
    std::size_t line_num = 0;
    const std::int32_t dots_width = active_font(*canvas.value()).utf8_width("...");

    auto glyph_w = [&](char c) -> std::int32_t {
        return active_font(*canvas.value()).glyph_width(static_cast<std::uint8_t>(c));
    };

    bool full_processed = false;
    for(std::size_t i = 0; !full_processed && line_num < max_lines;) {
        const char c = i < text.size() ? text[i] : '\0';
        line_len++;
        if(prev_font != current_font) {
            const FontParams& fp = font_params[current_font];
            leading_min = std::max(leading_min, fp.leading_min);
            leading_default = std::max(leading_default, fp.leading_default);
            line_height = std::max(line_height, fp.height);
            line_descender = std::max(line_descender, fp.descender);
            prev_font = current_font;
        }
        if(c == '\x1b' && i + 1 < text.size()) {
            ++i;
            line_len++;
            const char marker = text[i];
            if(marker == '#') {
                current_font = bold ? 1u : 0u;
                canvas.value()->font = current_font;
                bold = !bold;
            } else if(marker == '*') {
                current_font = mono ? 1u : 2u;
                canvas.value()->font = 2;
                mono = !mono;
            } else if(marker == '!') {
                inverse_present = true;
            }
            ++i;
            continue;
        }
        if(c != '\n' && c != '\0') {
            line_width += glyph_w(c);
        }
        if(c == '\n' || c == '\0' || line_width > width) {
            std::size_t advance = i + 1;
            if(line_width > width) {
                line_width -= glyph_w(c);
                line_len--;
                advance = i; // reprocess the overflowing glyph on the next line
            }
            if(c == '\0') full_processed = true;
            if(inverse_present) {
                leading_min += 1;
                leading_default += 1;
                inverse_present = false;
            }
            if(total_height_min + leading_min > height) break;
            Line& line = lines[line_num];
            line.start = line_start;
            // firmware counts the break character itself in len — the
            // trailing newline/nul draws as a zero-width glyph, harmless.
            line.len = line_len;
            line.leading_min = leading_min;
            line.leading_default = leading_default;
            line.height = line_height;
            line.descender = line_descender;
            total_height_min += leading_min;
            total_height_default += leading_default;
            if(h_align == 4) line.x = box_x + (width - line_width) / 2;
            else if(h_align == 1) line.x = box_x + (width - line_width);
            else line.x = box_x;
            line.y = total_height_min;
            line_num++;
            line_start = advance;
            leading_min = font_params[current_font].leading_min;
            leading_default = font_params[current_font].leading_default;
            line_height = font_params[current_font].height;
            line_descender = font_params[current_font].descender;
            line_width = 0;
            line_len = 0;
            i = advance;
            continue;
        }
        ++i;
    }

    // Vertical distribution, firmware-exact.
    if(line_num > 0) {
        if(total_height_default < height) {
            if(v_align == 2) lines[0].y = box_y + lines[0].height;
            else if(v_align == 4) lines[0].y = box_y + lines[0].height + (height - total_height_default) / 2;
            else if(v_align == 3) lines[0].y = box_y + lines[0].height + (height - total_height_default);
            else lines[0].y = box_y + lines[0].height;
            for(std::size_t i = 1; i < line_num; i++) {
                lines[i].y = lines[i - 1].y + lines[i - 1].leading_default;
            }
        } else if(line_num > 1) {
            // Tight fit: positions cascade from the measurement pass and the
            // round-robin distributes the leftover pixels one at a time.
            int free_pixels = height - total_height_min;
            int filled = 0;
            std::size_t j = 1;
            lines[0].y = box_y + lines[0].height;
            while(filled < free_pixels) {
                lines[j].y = lines[j - 1].y + lines[j - 1].leading_min + 1;
                filled++;
                j = j % (line_num - 1) + 1;
            }
        }
    }

    // Draw pass: per-glyph so inverse spans and font switches land exactly.
    canvas.value()->font = 1;
    bold = mono = false;
    bool inverse = false;
    current_font = 1;
    for(std::size_t li = 0; li < line_num; li++) {
        Line& line = lines[li];
        std::int32_t pen_x = line.x;
        for(std::size_t j = 0; j < line.len; j++) {
            const char c = text[line.start + j];
            if(c == '\x1b' && j + 1 < line.len) {
                ++j;
                const char marker = text[line.start + j];
                if(marker == '#') {
                    current_font = bold ? 1u : 0u;
                    canvas.value()->font = current_font;
                    bold = !bold;
                    continue;
                }
                if(marker == '*') {
                    current_font = mono ? 1u : 2u;
                    canvas.value()->font = current_font;
                    mono = !mono;
                    continue;
                }
                if(marker == '!') {
                    inverse = !inverse;
                    continue;
                }
                continue;
            }
            canvas.value()->font = current_font;
            const std::int32_t gw = glyph_w(c);
            if(inverse) {
                fill_rect(*canvas.value(), pen_x - 1, line.y - line.height - 1,
                    gw + 1, line.height + line.descender + 2, true);
                canvas.value()->color = 0;
                draw_text(*canvas.value(), pen_x, line.y, std::string(1, c));
                canvas.value()->color = 1;
            } else {
                if(li == line_num - 1 && strip_to_dots &&
                   pen_x + gw + dots_width > box_x + width) {
                    draw_text(*canvas.value(), pen_x, line.y, "...");
                    break;
                }
                draw_text(*canvas.value(), pen_x, line.y, std::string(1, c));
            }
            pen_x += gw;
        }
    }
    canvas.value()->font = 1;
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

    // Firmware steps lines by canvas_current_font_height — the u8g2 max
    // char height of the active font, plus one for haxrcorp4089 — and
    // stops once the baseline runs off the canvas bottom.
    const u8g2::Font font = active_font(*canvas.value());
    std::int32_t font_height = font.max_char_height();
    if(canvas.value()->font == 1) font_height += 1;
    std::int32_t yy = static_cast<std::int32_t>(y.value());
    std::string current;
    auto flush = [&]() {
        draw_text(*canvas.value(), static_cast<std::int32_t>(x.value()), yy, current);
        yy += font_height;
        current.clear();
    };
    for(char c : text.value()) {
        if(yy >= 64) break;
        if(c == '\n') {
            flush();
        } else {
            current += c;
        }
    }
    if(!current.empty() && yy < 64) flush();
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
        // Port of firmware elements_scrollable_text_line: when the string
        // overflows the width, the scroll offset rotates modulo the count
        // of hidden characters plus three, then the tail trims glyph by
        // glyph; the ellipsis variant reserves its width up front.
        canvas.value()->font = 1;
        const u8g2::Font font = active_font(*canvas.value());
        std::string line = full;
        std::int32_t budget = static_cast<std::int32_t>(width.value());
        const bool use_ellipsis = invocation.arg32(6) && invocation.arg32(6).value() != 0;
        if(font.utf8_width(line) > budget) {
            if(use_ellipsis) budget -= font.utf8_width("...");
            std::size_t scroll_size = line.size();
            std::int32_t right_width = 0;
            for(std::size_t i = line.size(); i > 0; i--) {
                right_width += font.glyph_width(static_cast<std::uint8_t>(line[i - 1]));
                if(right_width > budget) break;
                scroll_size--;
                if(!scroll_size) break;
            }
            if(scroll_size) {
                scroll_size += 3;
                const std::size_t effective = scroll.value() % scroll_size;
                line = effective < line.size() ? line.substr(effective) : "";
            }
            while(!line.empty() && font.utf8_width(line) > budget) line.pop_back();
            if(use_ellipsis) line += "...";
        }
        const bool centered =
            std::string(invocation.placement().name) == "elements_scrollable_text_line_centered";
        draw_aligned_line(*canvas.value(),
            centered ? static_cast<std::int32_t>(x.value() + width.value() / 2)
                     : static_cast<std::int32_t>(x.value()),
            static_cast<std::int32_t>(y.value()),
            centered ? 4u : 0u, 0u, line);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
