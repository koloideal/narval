#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/input_types.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/guest_work_queue.h>
#include <vector>

namespace narval {

class MonoFramebuffer {
public:
    static constexpr std::uint32_t width = 128;
    static constexpr std::uint32_t height = 64;
    static constexpr std::size_t byte_size = width * height / 8;

    MonoFramebuffer();
    void clear();
    void set_pixel(std::int32_t x, std::int32_t y, std::uint32_t color);
    bool pixel(std::uint32_t x, std::uint32_t y) const;
    const std::array<std::byte, byte_size>& bytes() const;

private:
    std::array<std::byte, byte_size> bytes_{};
};

class GuiService {
public:
    GuiService(HandleTable& handles, GuestWorkQueue& work_queue);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    Result<bool> inject_input(InputKey key, InputType type);
    MonoFramebuffer& framebuffer();
    const MonoFramebuffer& framebuffer() const;

private:
    struct CanvasObject {
        MonoFramebuffer* framebuffer;
        std::uint32_t color = 1;
        std::uint32_t font = 0;
        std::uint32_t orientation = 0;
    };
    struct ViewPortObject {
        std::uint32_t draw_callback = 0;
        std::uint32_t draw_context = 0;
        std::uint32_t input_callback = 0;
        std::uint32_t input_context = 0;
        std::uint32_t orientation = 0;
        bool enabled = true;
    };

    Result<void> view_port_alloc(ApiInvocation& invocation);
    Result<void> view_port_free(ApiInvocation& invocation);
    Result<void> view_port_set_orientation(ApiInvocation& invocation);
    Result<void> view_port_draw_callback_set(ApiInvocation& invocation);
    Result<void> view_port_input_callback_set(ApiInvocation& invocation);
    Result<void> view_port_enabled_set(ApiInvocation& invocation);
    Result<void> view_port_update(ApiInvocation& invocation);
    Result<void> gui_add_view_port(ApiInvocation& invocation);
    Result<void> gui_remove_view_port(ApiInvocation& invocation);
    Result<void> canvas_set_color(ApiInvocation& invocation);
    Result<void> canvas_set_font(ApiInvocation& invocation);
    Result<void> canvas_draw_dot(ApiInvocation& invocation);
    Result<void> canvas_draw_box(ApiInvocation& invocation);
    Result<void> canvas_draw_frame(ApiInvocation& invocation);
    Result<void> canvas_draw_rframe(ApiInvocation& invocation);
    Result<void> canvas_draw_line(ApiInvocation& invocation);
    Result<void> canvas_draw_str(ApiInvocation& invocation);
    Result<void> canvas_draw_str_aligned(ApiInvocation& invocation);
    Result<void> canvas_draw_icon(ApiInvocation& invocation);
    Result<void> canvas_clear(ApiInvocation& invocation);
    Result<void> canvas_commit(ApiInvocation& invocation);
    Result<void> canvas_width(ApiInvocation& invocation);
    Result<void> canvas_height(ApiInvocation& invocation);
    Result<void> canvas_current_font_height(ApiInvocation& invocation);
    Result<void> canvas_draw_circle(ApiInvocation& invocation);
    Result<void> canvas_draw_disc(ApiInvocation& invocation);
    Result<void> canvas_draw_rbox(ApiInvocation& invocation);
    Result<void> canvas_draw_xbm(ApiInvocation& invocation);
    Result<void> canvas_glyph_width(ApiInvocation& invocation);
    void draw_circle_impl(CanvasObject& canvas, std::int32_t cx, std::int32_t cy, std::int32_t r, bool fill);

    Result<std::shared_ptr<CanvasObject>> canvas_from(ApiInvocation& invocation);
    Result<std::shared_ptr<ViewPortObject>> view_port_from(ApiInvocation& invocation, std::size_t index);
    void set_canvas_pixel(CanvasObject& canvas, std::int32_t x, std::int32_t y);
    void draw_text(CanvasObject& canvas, std::int32_t x, std::int32_t y, const std::string& text);
    void draw_glyph(CanvasObject& canvas, std::int32_t x, std::int32_t y, char c);
    void fill_rect(CanvasObject& canvas, std::int32_t x, std::int32_t y, std::uint32_t w, std::uint32_t h, bool fill);
    void draw_line(CanvasObject& canvas, std::int32_t x1, std::int32_t y1, std::int32_t x2, std::int32_t y2);

    HandleTable* handles_;
    GuestWorkQueue* work_queue_;
    MonoFramebuffer framebuffer_;
    std::uint32_t canvas_handle_ = 0;
    std::uint32_t input_sequence_ = 0;
    std::uint32_t active_input_viewport_ = 0;
};

} // namespace narval
