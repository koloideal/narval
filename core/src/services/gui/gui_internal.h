#pragma once

// Shared internals of the GuiService module translation units. The service
// class is one unit; its implementation is split along the firmware's own
// module seams (canvas, view_port, view_dispatcher, scene_manager, widgets,
// elements), and these helpers are common to every seam.

#include <narval/api/api_invocation.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>

#include <string>
#include <vector>

namespace narval {

inline Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

constexpr std::int32_t elements_font_height = 8;
constexpr std::int32_t elements_char_width = 6;
constexpr std::int32_t elements_canvas_width = 128;
constexpr std::int32_t elements_canvas_height = 64;

inline std::vector<std::string> elements_wrap_lines(
    const std::string& text,
    std::int32_t x,
    std::uint32_t horizontal) {
    std::int32_t available = elements_canvas_width - x;
    if(horizontal == 4) {
        available = std::min(x, elements_canvas_width - x) * 2;
    } else if(horizontal == 1) {
        available = x;
    }
    if(available < elements_char_width) available = elements_canvas_width;
    const std::size_t max_chars = static_cast<std::size_t>(available / elements_char_width);

    std::vector<std::string> lines;
    std::string current;
    for(char c : text) {
        if(c == '\n') {
            lines.push_back(current);
            current.clear();
            continue;
        }
        current += c;
        if(current.size() >= max_chars) {
            lines.push_back(current);
            current.clear();
        }
    }
    if(!current.empty()) lines.push_back(current);
    return lines;
}

inline Result<std::uint32_t> read_u32_array(GuestMemory& memory, std::uint32_t ptr, std::uint32_t count, std::vector<std::uint32_t>& out) {
    if(ptr == 0 || count == 0) return Result<std::uint32_t>::success(0);
    auto bytes = memory.read(GuestPtr{ptr}, count * 4);
    if(!bytes) return Result<std::uint32_t>::failure(bytes.error());
    for(std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t value = 0;
        for(int b = 0; b < 4; ++b) {
            value |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes.value()[i * 4 + b])) << (b * 8);
        }
        out.push_back(value);
    }
    return Result<std::uint32_t>::success(0);
}

} // namespace narval
