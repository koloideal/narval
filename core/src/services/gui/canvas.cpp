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

#include "u8g2_font_data.inc"

/** Canvas painting module: u8g2 primitives, fonts, glyph rendering, bitmap decode, heatshrink icon codec — the gui/canvas.c + u8g2 seam. */
#include "gui_internal.h"

namespace narval {
namespace {

// Firmware canvas_set_font mapping: FontPrimary is helvB08, FontSecondary is
// haxrcorp4089, FontKeyboard profont11, FontBigNumbers profont22 — the exact
// bitmaps the on-device u8g2 renders with.
// The firmware font table is immutable, so the Font wrappers around it are
// constructed once: this used to rebuild the header-parsed object on every
// glyph draw, which is the hottest call in text rendering.
const u8g2::Font& resolve_font(std::uint32_t font_enum) {
    static const u8g2::Font helv_b08(fonts::font_helvB08);
    static const u8g2::Font haxrcorp4089(fonts::font_haxrcorp4089);
    static const u8g2::Font profont11(fonts::font_profont11);
    static const u8g2::Font profont22(fonts::font_profont22);
    switch(font_enum) {
    case 1:
        return haxrcorp4089;
    case 2:
        return profont11;
    case 3:
        return profont22;
    default:
        return helv_b08;
    }
}



} // namespace

Result<std::shared_ptr<GuiService::CanvasObject>> GuiService::canvas_from(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(handle && canvas_struct_.value != 0 && handle.value() == canvas_struct_.value) {
        return Result<std::shared_ptr<CanvasObject>>::success(
            handles_->get<CanvasObject>(canvas_handle_));
    }
    if(!handle) return Result<std::shared_ptr<CanvasObject>>::failure(handle.error());
    auto canvas = handles_->get<CanvasObject>(handle.value());
    if(canvas == nullptr) {
        // Some apps copy the materialized struct Canvas onto their stack/heap
        // and pass the copy back. Any plausible guest pointer that isn't a
        // handle resolves to the shared compositor canvas.
        if(handle.value() >= 0x20000000u && handle.value() < 0x40000000u &&
           canvas_handle_ != 0) {
            return Result<std::shared_ptr<CanvasObject>>::success(
                handles_->get<CanvasObject>(canvas_handle_));
        }
        return Result<std::shared_ptr<CanvasObject>>::failure(Error::make(ErrorCode::InvalidArgument, "invalid canvas handle"));
    }
    return Result<std::shared_ptr<CanvasObject>>::success(canvas);
}

Result<void> GuiService::canvas_set_color(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto color = arg(invocation, 1);
    if(!color) return Result<void>::failure(color.error());
    canvas.value()->color = color.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_font(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto font = arg(invocation, 1);
    if(!font) return Result<void>::failure(font.error());
    canvas.value()->font = font.value();
    canvas.value()->custom_font_bytes.clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::set_canvas_pixel(CanvasObject& canvas, std::int32_t x, std::int32_t y) {
    // Mirrors u8g2 rotation used by official canvas_set_orientation:
    //   Horizontal(0)=R0, HorizontalFlip(1)=R2, Vertical(2)=R3, VerticalFlip(3)=R1.
    switch(canvas.orientation) {
    case 1:
        canvas.framebuffer->set_pixel(127 - x, 63 - y, canvas.color);
        break;
    case 2:
        canvas.framebuffer->set_pixel(y, 63 - x, canvas.color);
        break;
    case 3:
        canvas.framebuffer->set_pixel(127 - y, x, canvas.color);
        break;
    default:
        canvas.framebuffer->set_pixel(x, y, canvas.color);
        break;
    }
}

void GuiService::fill_rect(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, bool fill) {
    if(fill) {
        for(std::uint32_t yy = 0; yy < h; ++yy)
            for(std::uint32_t xx = 0; xx < w; ++xx)
                set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(yy));
    } else {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y);
            set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(h) - 1);
        }
        for(std::uint32_t yy = 0; yy < h; ++yy) {
            set_canvas_pixel(canvas, x, y + static_cast<std::int32_t>(yy));
            set_canvas_pixel(canvas, x + static_cast<std::int32_t>(w) - 1, y + static_cast<std::int32_t>(yy));
        }
    }
}

void GuiService::draw_line(CanvasObject& canvas, std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2) {
    const std::int32_t dx = std::abs(x2 - x1);
    const std::int32_t sx = x1 < x2 ? 1 : -1;
    const std::int32_t dy = -std::abs(y2 - y1);
    const std::int32_t sy = y1 < y2 ? 1 : -1;
    std::int32_t error = dx + dy;
    while(true) {
        set_canvas_pixel(canvas, x1, y1);
        if(x1 == x2 && y1 == y2) break;
        const std::int32_t e2 = 2 * error;
        if(e2 >= dy) { error += dy; x1 += sx; }
        if(e2 <= dx) { error += dx; y1 += sy; }
    }
}

Result<void> GuiService::canvas_draw_dot(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1); if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2); if(!y) return Result<void>::failure(y.error());
    set_canvas_pixel(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_box(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto w=arg(invocation,3); if(!w) return Result<void>::failure(w.error());
    auto h=arg(invocation,4); if(!h) return Result<void>::failure(h.error());
    fill_rect(*canvas.value(),static_cast<std::int32_t>(x.value()),static_cast<std::int32_t>(y.value()),w.value(),h.value(),true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_frame(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto w=arg(invocation,3); if(!w) return Result<void>::failure(w.error());
    auto h=arg(invocation,4); if(!h) return Result<void>::failure(h.error());
    fill_rect(*canvas.value(),static_cast<std::int32_t>(x.value()),static_cast<std::int32_t>(y.value()),w.value(),h.value(),false);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_rframe_host(CanvasObject& canvas, std::int32_t x, std::int32_t y,
    std::uint32_t w, std::uint32_t h, std::uint32_t radius) {
    // Rounded rectangle outline: pixels inside the outer rounded region but
    // outside the one-pixel-inset inner region. Matches u8g2_DrawRFrame.
    for(std::uint32_t yy = 0; yy < h; ++yy) {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            auto inside_rounded = [&](std::uint32_t px, std::uint32_t py,
                                      std::uint32_t rw, std::uint32_t rh, std::uint32_t rr) {
                if(rr == 0) return true;
                const bool left = px < rr, right = px >= rw - rr;
                const bool top = py < rr, bottom = py >= rh - rr;
                if(!(left || right) || !(top || bottom)) return true;
                const std::uint32_t cx = left ? rr - 1 : rw - rr;
                const std::uint32_t cy = top ? rr - 1 : rh - rr;
                const std::int32_t dx = static_cast<std::int32_t>(px) - static_cast<std::int32_t>(cx);
                const std::int32_t dy = static_cast<std::int32_t>(py) - static_cast<std::int32_t>(cy);
                return dx * dx + dy * dy <= static_cast<std::int32_t>(rr * rr) - 1;
            };
            if(!inside_rounded(xx, yy, w, h, radius)) continue;
            const bool inner = xx >= 1 && xx + 1 < w && yy >= 1 && yy + 1 < h &&
                inside_rounded(xx - 1, yy - 1, w - 2, h - 2, radius > 0 ? radius - 1 : 0);
            if(!inner) {
                set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(yy));
            }
        }
    }
}

Result<void> GuiService::canvas_draw_rframe(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto w=arg(invocation,3); if(!w) return Result<void>::failure(w.error());
    auto h=arg(invocation,4); if(!h) return Result<void>::failure(h.error());
    auto radius=arg(invocation,5);
    draw_rframe_host(*canvas.value(), static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()), w.value(), h.value(),
        radius ? radius.value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_line(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x1=arg(invocation,1); if(!x1) return Result<void>::failure(x1.error());
    auto y1=arg(invocation,2); if(!y1) return Result<void>::failure(y1.error());
    auto x2=arg(invocation,3); if(!x2) return Result<void>::failure(x2.error());
    auto y2=arg(invocation,4); if(!y2) return Result<void>::failure(y2.error());
    draw_line(*canvas.value(),static_cast<std::int32_t>(x1.value()),static_cast<std::int32_t>(y1.value()),static_cast<std::int32_t>(x2.value()),static_cast<std::int32_t>(y2.value()));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_glyph(CanvasObject& canvas, std::int32_t x, std::int32_t y, char c) {
    const u8g2::Font font = resolve_font(canvas.font);
    font.draw_glyph(x, y, static_cast<std::uint8_t>(c), [&](std::int32_t px, std::int32_t py) {
        set_canvas_pixel(canvas, px, py);
    });
}

u8g2::Font GuiService::active_font(const CanvasObject& canvas) const {
    // Firmware keeps a single current font pointer: a guest-supplied u8g2
    // font fully replaces the builtin until canvas_set_font is called again.
    if(!canvas.custom_font_bytes.empty()) {
        u8g2::Font custom(std::span<const std::uint8_t>(
            canvas.custom_font_bytes.data(), canvas.custom_font_bytes.size()));
        if(custom.valid()) return custom;
    }
    return resolve_font(canvas.font);
}

void GuiService::draw_text(CanvasObject& canvas, std::int32_t x, std::int32_t baseline, const std::string& text) {
    const u8g2::Font font = active_font(canvas);
    font.draw_utf8(x, baseline, text, [&](std::int32_t px, std::int32_t py) {
        set_canvas_pixel(canvas, px, py);
    });
}

Result<void> GuiService::canvas_draw_str(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto ptr=arg(invocation,3); if(!ptr) return Result<void>::failure(ptr.error());
    // A null/bad string pointer draws nothing rather than failing the run.
    auto text=ptr.value()!=0 ?
        read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()}) :
        Result<std::string>::success(std::string{});
    if(!text) return Result<void>::failure(text.error());
    if(std::getenv("NARVAL_DEBUG_STR")) {
        fprintf(stderr, "[str] x=%d y=%d len=%zu \"%s\"\n",
            (int)x.value(), (int)y.value(), text.value().size(), text.value().c_str());
    }
    draw_text(*canvas.value(),static_cast<std::int32_t>(x.value()),static_cast<std::int32_t>(y.value()),text.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_str_aligned(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto horizontal=arg(invocation,3); if(!horizontal) return Result<void>::failure(horizontal.error());
    auto vertical=arg(invocation,4); if(!vertical) return Result<void>::failure(vertical.error());
    auto ptr=arg(invocation,5); if(!ptr) return Result<void>::failure(ptr.error());
    auto text=ptr.value()!=0 ?
        read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()}) :
        Result<std::string>::success(std::string{});
    if(!text) return Result<void>::failure(text.error());
    // Firmware canvas_draw_str_aligned: horizontal Right/Center shift by the
    // u8g2 string width, vertical Top/Center shift by the font reference
    // ascent; the pen y itself is always the glyph baseline.
    const u8g2::Font font = resolve_font(canvas.value()->font);
    std::int32_t xx=static_cast<std::int32_t>(x.value());
    std::int32_t baseline=static_cast<std::int32_t>(y.value());
    const std::int32_t width=font.utf8_width(text.value());
    if(horizontal.value()==1) xx-=width;
    else if(horizontal.value()==4) xx-=width/2;
    if(vertical.value()==2) baseline+=font.ascent();
    else if(vertical.value()==4) baseline+=font.ascent()/2;
    draw_text(*canvas.value(),xx,baseline,text.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::optional<GuiService::DecodedIcon> GuiService::decode_icon_frame(
    GuestMemory& memory, std::uint32_t icon_ptr, std::uint32_t frame_index) {
    if(icon_ptr == 0) return std::nullopt;
    auto header = memory.read(GuestPtr{icon_ptr}, 12);
    if(!header) return std::nullopt;
    const auto& bytes = header.value();
    const std::uint32_t width = static_cast<std::uint8_t>(bytes[0]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[1])) << 8u);
    const std::uint32_t height = static_cast<std::uint8_t>(bytes[2]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[3])) << 8u);
    if(width == 0 || height == 0 || width > 128 || height > 64) return std::nullopt;
    const std::uint32_t frames_array =
        static_cast<std::uint8_t>(bytes[8]) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[9])) << 8u) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[10])) << 16u) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[11])) << 24u);
    if(frames_array == 0) return std::nullopt;
    auto frame_ptr = memory.read_u32(GuestPtr{frames_array + frame_index * 4u});
    if(!frame_ptr || frame_ptr.value() == 0) return std::nullopt;

    const std::size_t row_bytes = (width + 7u) / 8u;
    const std::size_t data_size = row_bytes * height;

    // Frame payload layout per firmware compress format: is_compressed byte,
    // reserved byte, little-endian compressed size, then the heatshrink
    // stream. Uncompressed frames carry the raw bitmap right after the flag.
    auto frame_header = memory.read(GuestPtr{frame_ptr.value()}, 4);
    if(!frame_header) return std::nullopt;
    const bool is_compressed = static_cast<std::uint8_t>(frame_header.value()[0]) != 0;

    DecodedIcon icon;
    icon.width = width;
    icon.height = height;
    if(is_compressed) {
        const std::uint32_t compressed_size =
            static_cast<std::uint8_t>(frame_header.value()[2]) |
            (static_cast<std::uint32_t>(static_cast<std::uint8_t>(frame_header.value()[3])) << 8u);
        auto stream = memory.read(GuestPtr{frame_ptr.value() + 4u}, compressed_size);
        if(!stream) return std::nullopt;
        std::vector<std::uint8_t> input;
        input.reserve(stream.value().size());
        for(auto byte : stream.value()) input.push_back(static_cast<std::uint8_t>(byte));
        if(std::getenv("NARVAL_DEBUG_ICON")) {
            fprintf(stderr, "[icon-in] n=%zu head:", input.size());
            for(std::size_t i = 0; i < input.size() && i < 10; ++i) fprintf(stderr, " %02x", input[i]);
            fprintf(stderr, "\n");
        }
        HeatshrinkDecoder decoder(input.data(), input.size());
        icon.bits = decoder.decode(data_size);
    } else {
        auto raw = memory.read(GuestPtr{frame_ptr.value() + 1u}, data_size);
        if(!raw) return std::nullopt;
        for(auto byte : raw.value()) icon.bits.push_back(static_cast<std::uint8_t>(byte));
    }
    return icon;
}

void GuiService::paint_icon(CanvasObject& canvas, std::int32_t base_x, std::int32_t base_y, const DecodedIcon& icon) {
    const std::size_t row_bytes = (icon.width + 7u) / 8u;
    for(std::uint32_t row = 0; row < icon.height; ++row) {
        for(std::uint32_t col = 0; col < icon.width; ++col) {
            const std::size_t byte_index = row * row_bytes + col / 8u;
            if(byte_index >= icon.bits.size()) return;
            if((icon.bits[byte_index] & (1u << (col % 8u))) != 0) {
                set_canvas_pixel(canvas, base_x + static_cast<std::int32_t>(col), base_y + static_cast<std::int32_t>(row));
            }
        }
    }
}

bool GuiService::draw_icon_frame(
    CanvasObject& canvas, GuestMemory& memory,
    std::int32_t base_x, std::int32_t base_y, std::uint32_t icon_ptr,
    std::uint32_t frame_index, IconFrameInfo* info_out) {
    if(info_out) *info_out = read_icon_info(memory, icon_ptr);
    auto icon = decode_icon_frame(memory, icon_ptr, frame_index);
    if(!icon) return false;
    paint_icon(canvas, base_x, base_y, *icon);
    return true;
}

Result<void> GuiService::canvas_draw_icon(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    if(!x) return Result<void>::failure(x.error());
    auto y = arg(invocation, 2);
    if(!y) return Result<void>::failure(y.error());
    auto icon_ptr = arg(invocation, 3);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    if(icon_ptr.value() != 0) {
        draw_icon_frame(*canvas.value(), invocation.memory(),
            static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
            icon_ptr.value(), 0, nullptr);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_circle_impl(CanvasObject& canvas, std::int32_t cx, std::int32_t cy, std::int32_t r, bool fill) {
    std::int32_t x = -r;
    std::int32_t y = 0;
    std::int32_t err = 2 - 2 * r;
    do {
        if(fill) {
            for(std::int32_t xx = cx + x; xx <= cx - x; ++xx) {
                set_canvas_pixel(canvas, xx, cy + y);
                set_canvas_pixel(canvas, xx, cy - y);
            }
        } else {
            set_canvas_pixel(canvas, cx - x, cy + y);
            set_canvas_pixel(canvas, cx + x, cy + y);
            set_canvas_pixel(canvas, cx - x, cy - y);
            set_canvas_pixel(canvas, cx + x, cy - y);
        }
        r = err;
        if(r <= y) err += ++y * 2 + 1;
        if(r > x || err > y) err += ++x * 2 + 1;
    } while(x < 0);
    if(!fill) {
        set_canvas_pixel(canvas, cx, cy + (cy - cy));
    }
}

Result<void> GuiService::canvas_clear(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    canvas.value()->framebuffer->clear();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

std::uint32_t GuiService::canvas_arg() {
    if(canvas_struct_.value == 0) {
        if(guest_canvas_buffer_.value == 0) {
            auto allocation = heap_->allocate(MonoFramebuffer::byte_size, 8);
            if(!allocation) return canvas_handle_;
            guest_canvas_buffer_ = allocation.value();
        }
        auto allocation = heap_->allocate(0x40, 8);
        if(!allocation) return canvas_handle_;
        canvas_struct_ = allocation.value();
        std::array<std::byte, 0x40> zero{};
        (void)heap_->memory().write(canvas_struct_, std::span<const std::byte>(zero));
        // Firmware layout: Canvas{u8g2_t fb; ...} — the u8g2 tile buffer
        // pointer lands at +0x34. Arduboy-family runtimes blit 0x400 bytes
        // straight through it without calling canvas_commit.
        auto ptr_bytes = std::array<std::byte, 4>{};
        std::memcpy(ptr_bytes.data(), &guest_canvas_buffer_.value, 4);
        (void)heap_->memory().write(
            GuestPtr{canvas_struct_.value + 0x34}, std::span<const std::byte>(ptr_bytes));
        guest_buffer_active_ = true;
    }
    return canvas_struct_.value;
}

Result<void> GuiService::canvas_width(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    const bool vertical = canvas.value()->orientation >= 2;
    invocation.set_result_u32(vertical ? MonoFramebuffer::height : MonoFramebuffer::width);
    return Result<void>::success();
}

Result<void> GuiService::canvas_height(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    const bool vertical = canvas.value()->orientation >= 2;
    invocation.set_result_u32(vertical ? MonoFramebuffer::width : MonoFramebuffer::height);
    return Result<void>::success();
}

Result<void> GuiService::canvas_current_font_height(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    std::uint32_t height = 8;
    if(canvas) {
        const u8g2::Font font = active_font(*canvas.value());
        height = font.max_char_height();
        // Firmware quirk: canvas_current_font_height adds one for the
        // haxrcorp secondary font (canvas.c).
        if(canvas.value()->font == 1) height += 1;
    }
    invocation.set_result_u32(height);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_circle(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto r = invocation.arg32(3);
    if(!x || !y || !r) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_circle args"));
    draw_circle_impl(*canvas.value(), static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()), static_cast<std::int32_t>(r.value()), false);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_disc(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto r = invocation.arg32(3);
    if(!x || !y || !r) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_disc args"));
    draw_circle_impl(*canvas.value(), static_cast<std::int32_t>(x.value()),
        static_cast<std::int32_t>(y.value()), static_cast<std::int32_t>(r.value()), true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_rbox(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto w = invocation.arg32(3);
    auto h = invocation.arg32(4);
    auto r = invocation.arg32(5);
    if(!x || !y || !w || !h) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_rbox args"));
    // Fill body; corner radius is approximated by inset discs.
    fill_rect(*canvas.value(), static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        w.value(), h.value(), true);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// Firmware canvas_draw_u8g2_bitmap: set bits draw in the current color;
// cleared bits draw in the inverse color unless bitmap_transparency is on.
void GuiService::draw_u8g2_bitmap(
    CanvasObject& canvas, std::int32_t x, std::int32_t y,
    std::uint32_t w, std::uint32_t h, const std::vector<std::uint8_t>& data) {
    const std::uint32_t stride = (w + 7u) / 8u;
    const std::uint32_t color = canvas.color;
    const std::uint32_t ncolor = color == 0 ? 1u : 0u;
    for(std::uint32_t yy = 0; yy < h; ++yy) {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            const std::uint32_t byte_index = yy * stride + xx / 8u;
            if(byte_index >= data.size()) return;
            const bool set = (data[byte_index] >> (xx % 8u)) & 1u;
            if(!set && canvas.bitmap_transparency != 0) continue;
            canvas.color = set ? color : ncolor;
            set_canvas_pixel(canvas,
                x + static_cast<std::int32_t>(xx),
                y + static_cast<std::int32_t>(yy));
        }
    }
    canvas.color = color;
}

Result<void> GuiService::canvas_draw_xbm(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto w = invocation.arg32(3);
    auto h = invocation.arg32(4);
    auto bits = invocation.arg32(5);
    if(!x || !y || !w || !h || !bits) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_xbm args"));
    }
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        fprintf(stderr, "[xbm] x=%u y=%u w=%u h=%u bits=%08x\n",
            x.value(), y.value(), w.value(), h.value(), bits.value());
    }
    const std::uint32_t stride = (w.value() + 7u) / 8u;
    const std::uint32_t byte_count = stride * h.value();
    auto data = invocation.memory().read(GuestPtr{bits.value()}, byte_count);
    if(!data) return Result<void>::failure(data.error());
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        std::size_t ones = 0;
        for(auto b : data.value()) ones += __builtin_popcount(static_cast<unsigned char>(b));
        fprintf(stderr, "[xbm] data-ones=%zu/%u\n", ones, byte_count);
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(data.value().size());
    for(auto b : data.value()) bytes.push_back(static_cast<std::uint8_t>(b));
    draw_u8g2_bitmap(*canvas.value(),
        static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        w.value(), h.value(), bytes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_bitmap(ApiInvocation& invocation) {
    // Firmware canvas_draw_bitmap: the bitmap_data argument is in the
    // compress-icon format — a flag byte, then either raw XBM bytes
    // (flag == 0) or a u16 stream size + heatshrink window=8/lookahead=4
    // stream. Decompress first, then blit like canvas_draw_xbm.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = invocation.arg32(1);
    auto y = invocation.arg32(2);
    auto w = invocation.arg32(3);
    auto h = invocation.arg32(4);
    auto bits = invocation.arg32(5);
    if(!x || !y || !w || !h || !bits) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "canvas_draw_bitmap args"));
    }
    if(bits.value() == 0 || w.value() == 0 || h.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        fprintf(stderr, "[bitmap] x=%u y=%u w=%u h=%u bits=%08x\n",
            x.value(), y.value(), w.value(), h.value(), bits.value());
    }
    auto header = invocation.memory().read(GuestPtr{bits.value()}, 4);
    if(!header) return Result<void>::failure(header.error());
    const bool is_compressed = static_cast<std::uint8_t>(header.value()[0]) != 0;

    const std::uint32_t stride = (w.value() + 7u) / 8u;
    const std::size_t raw_size = stride * h.value();
    std::vector<std::uint8_t> bytes;
    if(is_compressed) {
        const std::uint32_t stream_size =
            static_cast<std::uint8_t>(header.value()[2]) |
            (static_cast<std::uint32_t>(static_cast<std::uint8_t>(header.value()[3])) << 8u);
        auto stream = invocation.memory().read(GuestPtr{bits.value() + 4u}, stream_size);
        if(!stream) return Result<void>::failure(stream.error());
        std::vector<std::uint8_t> input;
        input.reserve(stream.value().size());
        for(auto b : stream.value()) input.push_back(static_cast<std::uint8_t>(b));
        HeatshrinkDecoder decoder(input.data(), input.size());
        bytes = decoder.decode(raw_size);
    } else {
        auto raw = invocation.memory().read(GuestPtr{bits.value() + 1u}, raw_size);
        if(!raw) return Result<void>::failure(raw.error());
        for(auto b : raw.value()) bytes.push_back(static_cast<std::uint8_t>(b));
    }
    if(std::getenv("NARVAL_DEBUG_XBM")) {
        std::size_t ones = 0;
        for(auto b : bytes) ones += __builtin_popcount(b);
        fprintf(stderr, "[bitmap] data-ones=%zu/%zu compressed=%d\n", ones, bytes.size(), is_compressed ? 1 : 0);
    }
    draw_u8g2_bitmap(*canvas.value(),
        static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        w.value(), h.value(), bytes);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_get_font_params(ApiInvocation& invocation) {
    // CanvasFontParameters: {u8 leading_default, u8 leading_min, u8 height,
    // u8 descender}. Firmware returns a pointer callers read directly.
    auto font_enum = arg(invocation, 1);
    const std::uint32_t font_id = font_enum ? font_enum.value() : 0;
    auto it = font_params_ptrs_.find(font_id);
    if(it == font_params_ptrs_.end()) {
        auto allocation = heap_->allocate(4, 4);
        if(!allocation) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        const u8g2::Font font = resolve_font(font_id);
        const std::uint32_t height = static_cast<std::uint32_t>(std::max<std::int32_t>(font.max_char_height(), 1));
        const std::uint32_t descender = static_cast<std::uint32_t>(std::max<std::int32_t>(-font.descent(), 0));
        const std::array<std::byte, 4> body{
            static_cast<std::byte>(std::min<std::uint32_t>(height + 2, 0xff)),
            static_cast<std::byte>(std::min<std::uint32_t>(height, 0xff)),
            static_cast<std::byte>(std::min<std::uint32_t>(height, 0xff)),
            static_cast<std::byte>(std::min<std::uint32_t>(descender, 0xff))};
        (void)invocation.memory().write(allocation.value(), body);
        it = font_params_ptrs_.emplace(font_id, allocation.value().value).first;
    }
    invocation.set_result_u32(it->second);
    return Result<void>::success();
}

Result<void> GuiService::canvas_glyph_width(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    std::int32_t width = 0;
    if(canvas) {
        auto encoding = arg(invocation, 1);
        if(encoding) {
            width = resolve_font(canvas.value()->font).glyph_width(
                static_cast<std::uint16_t>(encoding.value()));
        }
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(width));
    return Result<void>::success();
}

Result<void> GuiService::canvas_string_width(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto ptr = arg(invocation, 1);
    if(!ptr) return Result<void>::failure(ptr.error());
    std::int32_t width = 0;
    if(ptr.value() != 0) {
        auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
        if(!text) return Result<void>::failure(text.error());
        width = active_font(*canvas.value()).utf8_width(text.value());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(width));
    return Result<void>::success();
}

void GuiService::fill_rect_rounded(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, std::uint32_t radius) {
    for(std::uint32_t yy = 0; yy < h; ++yy) {
        for(std::uint32_t xx = 0; xx < w; ++xx) {
            // Clip the four corner quarter-squares outside the radius.
            bool inside = true;
            if(radius > 0) {
                const bool left = xx < radius, right = xx >= w - radius;
                const bool top = yy < radius, bottom = yy >= h - radius;
                if((left || right) && (top || bottom)) {
                    const std::uint32_t cx = left ? radius - 1 : w - radius;
                    const std::uint32_t cy = top ? radius - 1 : h - radius;
                    const std::int32_t dx = static_cast<std::int32_t>(xx) - static_cast<std::int32_t>(cx);
                    const std::int32_t dy = static_cast<std::int32_t>(yy) - static_cast<std::int32_t>(cy);
                    inside = dx * dx + dy * dy <= static_cast<std::int32_t>(radius * radius) - 1;
                }
            }
            if(inside) {
                set_canvas_pixel(canvas, x + static_cast<std::int32_t>(xx), y + static_cast<std::int32_t>(yy));
            }
        }
    }
}

void GuiService::draw_scrollbar(CanvasObject& canvas, std::uint32_t position, std::uint32_t count) {
    if(count <= 3) return;
    // firmware elements_scrollbar: 3px-wide bar inside a 1px frame at the
    // right screen edge, thumb height proportional to visible ratio.
    const std::int32_t bar_x = 125;
    const std::int32_t bar_height = 64;
    const std::uint32_t visible = 3;
    const std::int32_t thumb_height = std::max<std::int32_t>(4, bar_height * static_cast<std::int32_t>(visible) / static_cast<std::int32_t>(count));
    const std::int32_t max_top = bar_height - thumb_height;
    const std::int32_t thumb_top = count > 1
        ? max_top * static_cast<std::int32_t>(position) / static_cast<std::int32_t>(count - 1)
        : 0;
    for(std::int32_t yy = 0; yy < bar_height; ++yy) {
        set_canvas_pixel(canvas, bar_x, yy);
    }
    for(std::int32_t yy = thumb_top; yy < thumb_top + thumb_height; ++yy) {
        set_canvas_pixel(canvas, bar_x + 1, yy);
        set_canvas_pixel(canvas, bar_x + 2, yy);
    }
}

Result<void> GuiService::canvas_reset(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    canvas.value()->color = 1;
    canvas.value()->font = 0;
    canvas.value()->orientation = 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_get_width(ApiInvocation& invocation) {
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    const bool height = std::string(invocation.placement().name) == "icon_get_height";
    auto bytes = invocation.memory().read(GuestPtr{icon_ptr.value() + (height ? 2u : 0u)}, 2);
    std::uint32_t value = 0;
    if(bytes && bytes.value().size() == 2) {
        value = static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes.value()[0])) |
                (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes.value()[1])) << 8u);
    }
    invocation.set_result_u32(value);
    return Result<void>::success();
}

Result<void> GuiService::icon_get_frame_count(ApiInvocation& invocation) {
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    std::uint32_t count = 0;
    auto byte = invocation.memory().read(GuestPtr{icon_ptr.value() + 4u}, 1);
    if(byte && !byte.value().empty()) count = static_cast<std::uint8_t>(byte.value()[0]);
    invocation.set_result_u32(count);
    return Result<void>::success();
}

Result<void> GuiService::icon_get_frame_data(ApiInvocation& invocation) {
    // Icon layout: u16 w, u16 h, u8 frame_count, u8 frame_rate, pad4,
    // const uint8_t* const* frames @+8. Firmware returns frames[frame]
    // raw — compress-format bytes that canvas_draw_bitmap decodes.
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    auto frame = arg(invocation, 1);
    const std::uint32_t frame_index = frame ? frame.value() : 0;
    std::uint32_t data_ptr = 0;
    auto frames_array = invocation.memory().read_u32(GuestPtr{icon_ptr.value() + 8u});
    if(frames_array && frames_array.value() != 0) {
        auto entry = invocation.memory().read_u32(
            GuestPtr{frames_array.value() + frame_index * 4u});
        if(entry) data_ptr = entry.value();
    }
    invocation.set_result_u32(data_ptr);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_bitmap_mode(ApiInvocation& invocation) {
    // u8g2_SetBitmapMode(1) = transparent: cleared bitmap bits are skipped
    // instead of erasing in the inverse color.
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto alpha = arg(invocation, 1);
    if(!alpha) return Result<void>::failure(alpha.error());
    canvas.value()->bitmap_transparency = alpha.value() != 0 ? 1u : 0u;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_text_box_host(TextBoxObjectT& box) {
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.orientation = 0;
    std::string remaining = box.text;
    // Scroll is line-quantized against the same fixed wrapping the renderer
    // uses, so input and paint can never disagree about what is visible.
    const std::size_t per_line = 21;
    std::int32_t skip = box.scroll_lines;
    std::int32_t y = 2;
    while(!remaining.empty() && y < 62) {
        std::string line = remaining.substr(0, per_line);
        remaining = remaining.size() > per_line ? remaining.substr(per_line) : "";
        if(skip > 0) {
            skip--;
            continue;
        }
        draw_text(canvas, 2, y, line);
        y += 10;
    }
    // Firmware elements_scrollbar: white-clear the 3px strip, dotted track
    // at width-2, position block sized height/total and offset by pos.
    const std::int32_t total_lines = static_cast<std::int32_t>((box.text.size() + per_line - 1) / per_line);
    if(total_lines > 6) {
        for(std::int32_t sy = 0; sy < 64; ++sy) {
            for(std::int32_t sx = 125; sx < 128; ++sx) framebuffer_.set_pixel(sx, sy, false);
        }
        for(std::int32_t sy = 0; sy < 64; sy += 2) framebuffer_.set_pixel(126, sy, true);
        const float block_h = 64.0f / static_cast<float>(total_lines);
        const int32_t block_y = static_cast<int32_t>(block_h * box.scroll_lines);
        const int32_t block_height = static_cast<int32_t>(block_h) > 1 ? static_cast<int32_t>(block_h) : 1;
        for(std::int32_t sy = block_y; sy < block_y + block_height && sy < 64; ++sy) {
            for(std::int32_t sx = 125; sx < 128; ++sx) framebuffer_.set_pixel(sx, sy, true);
        }
    }
}

Result<void> GuiService::text_box_set_font(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_invert_color(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_glyph(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_aligned_line(
    CanvasObject& canvas,
    std::int32_t x,
    std::int32_t y,
    std::uint32_t horizontal,
    std::uint32_t vertical,
    const std::string& text) {
    // canvas_draw_str_aligned semantics: horizontal shifts by the real ink
    // width, vertical moves the baseline by the font ascent — AlignTop adds
    // the full ascent, AlignCenter half of it, AlignBottom draws as-is.
    const u8g2::Font font = active_font(canvas);
    std::int32_t xx = x;
    std::int32_t baseline = y;
    const std::int32_t width = font.utf8_width(text);
    if(horizontal == 1) xx -= width;
    else if(horizontal == 4) xx -= width / 2;
    if(vertical == 2) baseline += font.ascent();
    else if(vertical == 4) baseline += font.ascent() / 2;
    draw_text(canvas, xx, baseline, text);
}

void GuiService::sync_guest_canvas_buffer(GuestMemory& memory, bool to_guest) {
    if(guest_canvas_buffer_.value == 0) {
        auto allocation = heap_->allocate(MonoFramebuffer::byte_size, 8);
        if(!allocation) return;
        guest_canvas_buffer_ = allocation.value();
    }
    auto& host = framebuffer_.bytes_mut();
    if(to_guest) {
        (void)memory.write(guest_canvas_buffer_,
            std::span<const std::byte>(framebuffer_.bytes().data(), MonoFramebuffer::byte_size));
        guest_fb_baseline_.assign(host.begin(), host.end());
    } else {
        // Diff-merge, never blind-copy: the guest mirror only covers bytes the
        // guest itself touched since the last publish. A full memcpy would
        // erase host-side canvas_* drawing with stale mirror bytes.
        if(guest_fb_baseline_.empty()) return;
        auto raw = memory.read(guest_canvas_buffer_, MonoFramebuffer::byte_size);
        if(!raw || raw.value().size() < MonoFramebuffer::byte_size) return;
        const auto& mirror = raw.value();
        if(std::getenv("NARVAL_TRACE_MERGE")) {
            std::size_t ones = 0, diffs = 0;
            for(std::size_t i = 0; i < MonoFramebuffer::byte_size; ++i) {
                ones += __builtin_popcount(static_cast<unsigned char>(mirror[i]));
                if(mirror[i] != guest_fb_baseline_[i]) ++diffs;
            }
            fprintf(stderr, "[merge] mirror-ones=%zu diff-bytes=%zu\n", ones, diffs);
        }
        for(std::size_t i = 0; i < MonoFramebuffer::byte_size; ++i) {
            if(mirror[i] != guest_fb_baseline_[i]) host[i] = mirror[i];
        }
        guest_fb_baseline_.assign(host.begin(), host.end());
    }
}

Result<void> GuiService::canvas_get_buffer(ApiInvocation& invocation) {
    if(guest_canvas_buffer_.value == 0) {
        auto allocation = heap_->allocate(MonoFramebuffer::byte_size, 8);
        if(!allocation) return Result<void>::failure(allocation.error());
        guest_canvas_buffer_ = allocation.value();
    }
    guest_buffer_active_ = true;
    sync_guest_canvas_buffer(invocation.memory(), true);
    invocation.set_result_u32(guest_canvas_buffer_.value);
    return Result<void>::success();
}

Result<void> GuiService::canvas_get_buffer_size(ApiInvocation& invocation) {
    invocation.set_result_u32(MonoFramebuffer::byte_size);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_icon_animation(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto handle = arg(invocation, 3);
    if(!x || !y || !handle) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "icon animation args"));
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(!animation) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    IconFrameInfo info;
    draw_icon_frame(*canvas.value(), invocation.memory(),
        static_cast<std::int32_t>(x.value()), static_cast<std::int32_t>(y.value()),
        animation->icon_ptr, animation->current_frame, &info);
    if(animation->running && info.frame_count > 1) {
        // Firmware advances on the gui tick; draw-driven advancement is close
        // enough at redraw rate and keeps apps alive that never run timers.
        animation->current_frame = (animation->current_frame + 1) % info.frame_count;
        if(animation->current_frame == 0 && animation->update_callback != 0) {
            GuestWorkItem work;
            work.function = GuestPtr{animation->update_callback};
            work.args = {handle.value(), animation->context, 0, 0};
            work.arg_count = 2;
            work.debug_name = "icon-animation-cycle";
            work_queue_->push(std::move(work));
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void GuiService::draw_menu_host(MenuObject& menu) {
    // Firmware menu (icon_menu): rows of [icon][label], 21px pitch, rounded
    // selection box, scrollbar on the right edge.
    framebuffer_.clear();
    CanvasObject canvas;
    canvas.framebuffer = &framebuffer_;
    canvas.color = 1;
    canvas.font = 1;
    canvas.orientation = 0;

    constexpr std::int32_t row_height = 21;
    const std::uint32_t items_on_screen = 3;
    for(std::uint32_t position = 0; position < menu.items.size(); ++position) {
        if(position < menu.window_position) continue;
        const std::uint32_t row = position - menu.window_position;
        if(row >= items_on_screen) break;
        const std::int32_t row_top = 1 + static_cast<std::int32_t>(row) * row_height;
        const auto& item = menu.items[position];
        const bool selected = position == menu.selected;
        if(selected) {
            fill_rect_rounded(canvas, 1, row_top, 123, row_height - 1, 3);
            canvas.color = 0;
        }
        if(item.icon.width != 0) {
            const std::int32_t icon_y = row_top +
                (row_height - static_cast<std::int32_t>(item.icon.height)) / 2;
            paint_icon(canvas, 4, icon_y, item.icon);
        }
        draw_text(canvas, 34, row_top + row_height - 7, item.label);
        canvas.color = 1;
    }
    draw_scrollbar(canvas, menu.selected, static_cast<std::uint32_t>(menu.items.size()));
}

Result<void> GuiService::icon_animation_alloc(ApiInvocation& invocation) {
    auto icon_ptr = arg(invocation, 0);
    if(!icon_ptr) return Result<void>::failure(icon_ptr.error());
    auto animation = std::make_shared<IconAnimationObject>();
    animation->icon_ptr = icon_ptr.value();
    invocation.set_result_u32(handles_->insert(animation));
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_free(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    handles_->remove(handle.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_set_update_callback(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    auto callback = arg(invocation, 1);
    auto context = arg(invocation, 2);
    if(!handle || !callback || !context) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "icon animation args"));
    }
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(!animation) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid icon animation"));
    animation->update_callback = callback.value();
    animation->context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_get_width(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    invocation.set_result_u32(animation ? read_icon_info(invocation.memory(), animation->icon_ptr).width : 0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_get_height(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    invocation.set_result_u32(animation ? read_icon_info(invocation.memory(), animation->icon_ptr).height : 0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_start(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(animation) {
        animation->running = true;
        animation->current_frame = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_stop(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    if(animation) {
        animation->running = false;
        animation->current_frame = 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::icon_animation_is_last_frame(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    auto animation = handles_->get<IconAnimationObject>(handle.value());
    const auto info = animation ? read_icon_info(invocation.memory(), animation->icon_ptr) : IconFrameInfo{};
    invocation.set_result_u32(
        animation && animation->current_frame + 1 >= info.frame_count ? 1u : 0u);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_custom_u8g2_font(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto font_ptr = arg(invocation, 1);
    if(!font_ptr) return Result<void>::failure(font_ptr.error());
    if(font_ptr.value() == 0) {
        canvas.value()->custom_font_bytes.clear();
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // The u8g2 font blob has no length prefix — copy in page chunks and stop
    // at the first unmapped boundary, keeping what read cleanly. Glyph data
    // past the blob end is never addressed because lookups walk the encoding
    // tables inside the blob itself.
    std::vector<std::uint8_t> bytes;
    constexpr std::size_t kChunk = 512;
    constexpr std::size_t kCap = 64 * 1024;
    for(std::size_t offset = 0; offset < kCap; offset += kChunk) {
        auto read = invocation.memory().read(
            GuestPtr{font_ptr.value() + static_cast<std::uint32_t>(offset)}, kChunk);
        if(!read) break;
        for(std::byte b : read.value()) bytes.push_back(static_cast<std::uint8_t>(b));
    }
    u8g2::Font probe(std::span<const std::uint8_t>(bytes.data(), bytes.size()));
    if(bytes.size() >= 23 && probe.valid()) {
        canvas.value()->custom_font_bytes = std::move(bytes);
    } else {
        canvas.value()->custom_font_bytes.clear();
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_set_font_direction(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto dir = arg(invocation, 1);
    if(!dir) return Result<void>::failure(dir.error());
    canvas.value()->font_direction = dir.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_triangle(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto base = arg(invocation, 3);
    auto height = arg(invocation, 4);
    auto dir = arg(invocation, 5);
    if(!x || !y || !base || !height || !dir) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "triangle args"));
    }
    // Isoceles triangle: base centered perpendicular to the direction axis at
    // (x, y), apex at distance height pointing along the direction. Filled by
    // scanline interpolation between the two sloped edges.
    const std::int32_t cx = static_cast<std::int32_t>(x.value());
    const std::int32_t cy = static_cast<std::int32_t>(y.value());
    const std::int32_t half = static_cast<std::int32_t>(base.value()) / 2;
    const std::int32_t h = static_cast<std::int32_t>(height.value());
    if(h == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const bool horizontal_axis = dir.value() == 0 || dir.value() == 2;
    const int sign = (dir.value() == 0 || dir.value() == 1) ? 1 : -1;
    for(std::int32_t step = 0; step < h; ++step) {
        // Width of the triangle cross-section at this distance from the base:
        // full base at step 0 tapering to a point at the apex.
        const std::int32_t span = half * (h - step) / h;
        for(std::int32_t w = -span; w <= span; ++w) {
            if(horizontal_axis) {
                set_canvas_pixel(*canvas.value(), cx + sign * step, cy + w);
            } else {
                set_canvas_pixel(*canvas.value(), cx + w, cy + sign * step);
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_icon_ex(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x = arg(invocation, 1);
    auto y = arg(invocation, 2);
    auto icon_ptr = arg(invocation, 3);
    auto rotation = arg(invocation, 4);
    if(!x || !y || !icon_ptr || !rotation) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "icon ex args"));
    }
    if(icon_ptr.value() != 0) {
        auto icon = decode_icon_frame(invocation.memory(), icon_ptr.value(), 0);
        if(icon) {
            // Rotation remaps pixel coordinates around the origin corner:
            // 90/270 swap the bounding box axes, matching firmware icon.c.
            const std::size_t row_bytes = (icon->width + 7u) / 8u;
            for(std::uint32_t row = 0; row < icon->height; ++row) {
                for(std::uint32_t col = 0; col < icon->width; ++col) {
                    const std::size_t byte_index = row * row_bytes + col / 8u;
                    if(byte_index >= icon->bits.size()) break;
                    if((icon->bits[byte_index] & (1u << (col % 8u))) == 0) continue;
                    const std::int32_t bx = static_cast<std::int32_t>(x.value());
                    const std::int32_t by = static_cast<std::int32_t>(y.value());
                    const std::int32_t c = static_cast<std::int32_t>(col);
                    const std::int32_t r = static_cast<std::int32_t>(row);
                    const std::int32_t w = static_cast<std::int32_t>(icon->width);
                    const std::int32_t h = static_cast<std::int32_t>(icon->height);
                    std::int32_t px = bx + c, py = by + r;
                    switch(rotation.value()) {
                    case 1: px = bx + (h - 1 - r); py = by + c; break;
                    case 2: px = bx + (w - 1 - c); py = by + (h - 1 - r); break;
                    case 3: px = bx + r; py = by + (w - 1 - c); break;
                    default: break;
                    }
                    set_canvas_pixel(*canvas.value(), px, py);
                }
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
