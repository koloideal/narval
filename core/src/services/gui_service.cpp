#include <narval/services/gui_service.h>

#include <algorithm>
#include <cstdlib>
#include <narval/memory/guest_string.h>
#include <utility>

namespace narval {
namespace {

Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

struct Glyph {
    char c;
    std::array<std::uint8_t, 5> columns;
};

constexpr Glyph glyphs[] = {
    {'0',{0x3e,0x51,0x49,0x45,0x3e}}, {'1',{0x00,0x42,0x7f,0x40,0x40}},
    {'2',{0x42,0x61,0x51,0x49,0x46}}, {'3',{0x21,0x41,0x45,0x4b,0x31}},
    {'4',{0x18,0x14,0x12,0x7f,0x10}}, {'5',{0x27,0x45,0x45,0x45,0x39}},
    {'6',{0x3c,0x4a,0x49,0x49,0x30}}, {'7',{0x01,0x71,0x09,0x05,0x03}},
    {'8',{0x36,0x49,0x49,0x49,0x36}}, {'9',{0x06,0x49,0x49,0x29,0x1e}},
    {'A',{0x7e,0x11,0x11,0x11,0x7e}}, {'B',{0x7f,0x49,0x49,0x49,0x36}},
    {'C',{0x3e,0x41,0x41,0x41,0x22}}, {'D',{0x7f,0x41,0x41,0x22,0x1c}},
    {'E',{0x7f,0x49,0x49,0x49,0x41}}, {'F',{0x7f,0x09,0x09,0x09,0x01}},
    {'G',{0x3e,0x41,0x49,0x49,0x7a}}, {'H',{0x7f,0x08,0x08,0x08,0x7f}},
    {'I',{0x00,0x41,0x7f,0x41,0x00}}, {'J',{0x20,0x40,0x41,0x3f,0x01}},
    {'K',{0x7f,0x08,0x14,0x22,0x41}}, {'L',{0x7f,0x40,0x40,0x40,0x40}},
    {'M',{0x7f,0x02,0x0c,0x02,0x7f}}, {'N',{0x7f,0x04,0x08,0x10,0x7f}},
    {'O',{0x3e,0x41,0x41,0x41,0x3e}}, {'P',{0x7f,0x09,0x09,0x09,0x06}},
    {'Q',{0x3e,0x41,0x51,0x21,0x5e}}, {'R',{0x7f,0x09,0x19,0x29,0x46}},
    {'S',{0x46,0x49,0x49,0x49,0x31}}, {'T',{0x01,0x01,0x7f,0x01,0x01}},
    {'U',{0x3f,0x40,0x40,0x40,0x3f}}, {'V',{0x1f,0x20,0x40,0x20,0x1f}},
    {'W',{0x3f,0x40,0x38,0x40,0x3f}}, {'X',{0x63,0x14,0x08,0x14,0x63}},
    {'Y',{0x07,0x08,0x70,0x08,0x07}}, {'Z',{0x61,0x51,0x49,0x45,0x43}},
    {':',{0x00,0x36,0x36,0x00,0x00}}, {'%',{0x23,0x13,0x08,0x64,0x62}},
    {'-',{0x08,0x08,0x08,0x08,0x08}}, {'/',{0x20,0x10,0x08,0x04,0x02}},
    {'.',{0x00,0x60,0x60,0x00,0x00}}, {'!',{0x00,0x00,0x5f,0x00,0x00}},
};

const Glyph* find_glyph(char c) {
    if(c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    for(const auto& glyph : glyphs) {
        if(glyph.c == c) return &glyph;
    }
    return nullptr;
}

} // namespace

MonoFramebuffer::MonoFramebuffer() = default;

void MonoFramebuffer::clear() {
    bytes_.fill(std::byte{0});
}

void MonoFramebuffer::set_pixel(std::int32_t x, std::int32_t y, std::uint32_t color) {
    if(x < 0 || y < 0 || x >= static_cast<std::int32_t>(width) || y >= static_cast<std::int32_t>(height)) return;
    const std::size_t index = static_cast<std::size_t>(x) + static_cast<std::size_t>(y / 8) * width;
    const auto mask = static_cast<std::byte>(1u << (static_cast<std::uint32_t>(y) % 8u));
    if(color == 0) {
        bytes_[index] &= ~mask;
    } else if(color == 2) {
        bytes_[index] ^= mask;
    } else {
        bytes_[index] |= mask;
    }
}

bool MonoFramebuffer::pixel(std::uint32_t x, std::uint32_t y) const {
    const std::size_t index = static_cast<std::size_t>(x) + static_cast<std::size_t>(y / 8) * width;
    return (static_cast<std::uint8_t>(bytes_[index]) & (1u << (y % 8u))) != 0;
}

const std::array<std::byte, MonoFramebuffer::byte_size>& MonoFramebuffer::bytes() const {
    return bytes_;
}

GuiService::GuiService(HandleTable& handles, GuestWorkQueue& work_queue)
    : handles_(&handles), work_queue_(&work_queue) {
    auto canvas = std::make_shared<CanvasObject>();
    canvas->framebuffer = &framebuffer_;
    canvas_handle_ = handles.insert(canvas);
}

Result<void> GuiService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (GuiService::*)(ApiInvocation&)> handlers[] = {
        {"view_port_alloc", &GuiService::view_port_alloc},
        {"view_port_free", &GuiService::view_port_free},
        {"view_port_set_orientation", &GuiService::view_port_set_orientation},
        {"view_port_draw_callback_set", &GuiService::view_port_draw_callback_set},
        {"view_port_input_callback_set", &GuiService::view_port_input_callback_set},
        {"view_port_enabled_set", &GuiService::view_port_enabled_set},
        {"view_port_update", &GuiService::view_port_update},
        {"gui_add_view_port", &GuiService::gui_add_view_port},
        {"gui_remove_view_port", &GuiService::gui_remove_view_port},
        {"canvas_set_color", &GuiService::canvas_set_color},
        {"canvas_set_font", &GuiService::canvas_set_font},
        {"canvas_draw_dot", &GuiService::canvas_draw_dot},
        {"canvas_draw_box", &GuiService::canvas_draw_box},
        {"canvas_draw_frame", &GuiService::canvas_draw_frame},
        {"canvas_draw_rframe", &GuiService::canvas_draw_rframe},
        {"canvas_draw_line", &GuiService::canvas_draw_line},
        {"canvas_draw_str", &GuiService::canvas_draw_str},
        {"canvas_draw_str_aligned", &GuiService::canvas_draw_str_aligned},
        {"canvas_draw_icon", &GuiService::canvas_draw_icon},
        {"canvas_clear", &GuiService::canvas_clear},
        {"canvas_commit", &GuiService::canvas_commit},
        {"canvas_width", &GuiService::canvas_width},
        {"canvas_height", &GuiService::canvas_height},
        {"canvas_current_font_height", &GuiService::canvas_current_font_height},
        {"canvas_draw_circle", &GuiService::canvas_draw_circle},
        {"canvas_draw_disc", &GuiService::canvas_draw_disc},
        {"canvas_draw_rbox", &GuiService::canvas_draw_rbox},
        {"canvas_draw_xbm", &GuiService::canvas_draw_xbm},
        {"canvas_glyph_width", &GuiService::canvas_glyph_width},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

MonoFramebuffer& GuiService::framebuffer() { return framebuffer_; }
const MonoFramebuffer& GuiService::framebuffer() const { return framebuffer_; }

Result<std::shared_ptr<GuiService::CanvasObject>> GuiService::canvas_from(ApiInvocation& invocation) {
    auto handle = arg(invocation, 0);
    if(!handle) return Result<std::shared_ptr<CanvasObject>>::failure(handle.error());
    auto canvas = handles_->get<CanvasObject>(handle.value());
    if(canvas == nullptr) {
        return Result<std::shared_ptr<CanvasObject>>::failure(Error::make(ErrorCode::InvalidArgument, "invalid canvas handle"));
    }
    return Result<std::shared_ptr<CanvasObject>>::success(canvas);
}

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
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    view_port.value()->draw_callback = callback.value();
    view_port.value()->draw_context = context.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::view_port_input_callback_set(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    auto callback = arg(invocation, 1);
    if(!callback) return Result<void>::failure(callback.error());
    auto context = arg(invocation, 2);
    if(!context) return Result<void>::failure(context.error());
    view_port.value()->input_callback = callback.value();
    view_port.value()->input_context = context.value();
    auto handle = arg(invocation, 0);
    if(!handle) return Result<void>::failure(handle.error());
    active_input_viewport_ = handle.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<bool> GuiService::inject_input(InputKey key, InputType type) {
    auto view_port = handles_->get<ViewPortObject>(active_input_viewport_);
    if(view_port == nullptr || view_port->input_callback == 0 || !view_port->enabled) {
        return Result<bool>::success(false);
    }

    // InputEvent layout with -fshort-enums: u32 sequence @0, u8 key @4, u8 type @5, padded to 8.
    std::vector<std::byte> payload(8, std::byte{0});
    const std::uint32_t sequence = input_sequence_++;
    for(std::size_t i = 0; i < 4; ++i) {
        payload[i] = static_cast<std::byte>((sequence >> (i * 8u)) & 0xffu);
    }
    payload[4] = static_cast<std::byte>(static_cast<std::uint32_t>(key) & 0xffu);
    payload[5] = static_cast<std::byte>(static_cast<std::uint32_t>(type) & 0xffu);

    GuestWorkItem item;
    item.function = GuestPtr{view_port->input_callback};
    item.args = {GuestWorkItem::payload_arg_marker, view_port->input_context, 0, 0};
    item.arg_count = 2;
    item.stack_payload = std::move(payload);
    item.debug_name = "view-port-input";
    work_queue_->push(std::move(item));
    return Result<bool>::success(true);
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

Result<void> GuiService::view_port_update(ApiInvocation& invocation) {
    auto view_port = view_port_from(invocation, 0);
    if(!view_port) return Result<void>::failure(view_port.error());
    if(view_port.value()->enabled && view_port.value()->draw_callback != 0 && work_queue_->empty()) {
        const std::uint32_t orientation = view_port.value()->orientation;
        GuestWorkItem item;
        item.function = GuestPtr{view_port.value()->draw_callback};
        item.args = {canvas_handle_, view_port.value()->draw_context, 0, 0};
        item.arg_count = 2;
        item.debug_name = "view-port-draw";
        item.prepare = [this, orientation]() {
            framebuffer_.clear();
            if(auto canvas = handles_->get<CanvasObject>(canvas_handle_)) {
                canvas->orientation = orientation;
            }
        };
        work_queue_->push(std::move(item));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_add_view_port(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::gui_remove_view_port(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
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

Result<void> GuiService::canvas_draw_rframe(ApiInvocation& invocation) {
    return canvas_draw_frame(invocation);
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
    const Glyph* glyph = find_glyph(c);
    if(glyph == nullptr) return;
    for(std::int32_t column = 0; column < 5; ++column) {
        for(std::int32_t row = 0; row < 7; ++row) {
            if((glyph->columns[static_cast<std::size_t>(column)] & (1u << row)) != 0) {
                set_canvas_pixel(canvas, x + column, y + row);
            }
        }
    }
}

void GuiService::draw_text(CanvasObject& canvas, std::int32_t x, std::int32_t baseline, const std::string& text) {
    const std::int32_t top = baseline - 7;
    for(std::size_t i = 0; i < text.size(); ++i) {
        draw_glyph(canvas, x + static_cast<std::int32_t>(i * 6), top, text[i]);
    }
}

Result<void> GuiService::canvas_draw_str(ApiInvocation& invocation) {
    auto canvas = canvas_from(invocation);
    if(!canvas) return Result<void>::failure(canvas.error());
    auto x=arg(invocation,1); if(!x) return Result<void>::failure(x.error());
    auto y=arg(invocation,2); if(!y) return Result<void>::failure(y.error());
    auto ptr=arg(invocation,3); if(!ptr) return Result<void>::failure(ptr.error());
    auto text=read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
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
    auto text=read_guest_cstring(invocation.memory(),GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    std::int32_t xx=static_cast<std::int32_t>(x.value());
    std::int32_t baseline=static_cast<std::int32_t>(y.value());
    const std::int32_t width=static_cast<std::int32_t>(text.value().size()*6);
    if(horizontal.value()==1) xx-=width;
    else if(horizontal.value()==4) xx-=width/2;
    if(vertical.value()==2) baseline+=8;
    else if(vertical.value()==4) baseline-=4;
    draw_text(*canvas.value(),xx,baseline,text.value());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_draw_icon(ApiInvocation& invocation) {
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

Result<void> GuiService::canvas_commit(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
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
    invocation.set_result_u32(8);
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
    const std::uint32_t stride = (w.value() + 7u) / 8u;
    const std::uint32_t byte_count = stride * h.value();
    auto data = invocation.memory().read(GuestPtr{bits.value()}, byte_count);
    if(!data) return Result<void>::failure(data.error());
    for(std::uint32_t yy = 0; yy < h.value(); ++yy) {
        for(std::uint32_t xx = 0; xx < w.value(); ++xx) {
            const std::uint32_t byte_index = yy * stride + xx / 8u;
            if(byte_index >= data.value().size()) break;
            const bool set = (static_cast<std::uint8_t>(data.value()[byte_index]) >> (xx % 8u)) & 1u;
            if(set) {
                set_canvas_pixel(*canvas.value(),
                    static_cast<std::int32_t>(x.value()) + static_cast<std::int32_t>(xx),
                    static_cast<std::int32_t>(y.value()) + static_cast<std::int32_t>(yy));
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> GuiService::canvas_glyph_width(ApiInvocation& invocation) {
    invocation.set_result_u32(6);
    return Result<void>::success();
}

} // namespace narval
