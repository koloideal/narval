#pragma once

// Shared internals of the GuiService module translation units. The service
// class is one unit; its implementation is split along the firmware's own
// module seams (canvas, view_port, view_dispatcher, scene_manager, widgets,
// elements), and these helpers are common to every seam.

#include <narval/api/api_invocation.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>

#include <cstdint>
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

// Width-aware port of firmware elements_get_max_chars_to_fit +
// elements_multiline_text_aligned: lines fill the pixels the horizontal
// alignment leaves available, and a line broken mid-segment carries the
// firmware hyphen. Measuring with the real font is the whole point — the
// fixed 6px guess under-measured primary-font text by half and pushed
// centered lines off the right edge.
template<typename WidthFn>
inline std::vector<std::string> elements_wrap_lines_measured(
    const std::string& text,
    std::int32_t x,
    std::uint32_t horizontal,
    WidthFn&& width_of) {
    std::int32_t available = elements_canvas_width - x;
    if(horizontal == 4) { // AlignCenter
        available = std::min(x, elements_canvas_width - x) * 2;
    } else if(horizontal == 1) { // AlignRight
        available = x;
    }
    if(available < elements_char_width) available = elements_canvas_width;

    std::vector<std::string> lines;
    std::string remaining = text;
    while(!remaining.empty()) {
        const std::size_t newline = remaining.find('\n');
        const std::string segment = remaining.substr(0, newline);
        std::size_t fit = segment.size();
        while(fit > 0 && width_of(segment.substr(0, fit)) > available) --fit;
        if(fit == 0 && !segment.empty()) fit = 1;

        if(fit >= segment.size()) {
            // Whole segment fits; consume it and the newline if present.
            lines.push_back(segment);
            remaining = newline != std::string::npos ? remaining.substr(newline + 1) : "";
            continue;
        }
        // Mid-segment break: make room for the trailing dash, firmware style.
        // cut must stay above one or the tail equals the segment and the
        // loop makes no progress on pathologically narrow widths.
        std::size_t cut = fit < 2 ? 2 : fit;
        while(cut > 2 && width_of(segment.substr(0, cut - 1) + "-") > available) --cut;
        lines.push_back(segment.substr(0, cut - 1) + "-");
        const std::string tail = segment.substr(cut - 1);
        remaining = newline != std::string::npos
            ? tail + remaining.substr(newline)
            : tail;
    }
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

// Heatshrink decoder for firmware-compressed icon frames.
// Flipper SDK compresses icon bitmaps with window_sz2=8 and lookahead_sz2=4,
// bits packed MSB first; backreferences encode index then count, both biased by one.
class HeatshrinkDecoder {
public:
    HeatshrinkDecoder(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    // Canonical heatshrink semantics: backreferences index a circular window
    // of 2^window_sz2 bytes that starts zero-filled, not the produced output.
    // This is what allows streams to begin with a backreference (the zeros
    // case is literally how sparse bitmaps compress best), and overlapping
    // copies replicate through the window exactly like the firmware decoder.
    std::vector<std::uint8_t> decode(std::size_t expected_size) {
        std::vector<std::uint8_t> output;
        output.reserve(expected_size + 16);
        std::vector<std::uint8_t> window(window_size_, 0);
        std::uint32_t head_index = 0;
        const std::uint32_t mask = window_size_ - 1;
        auto emit = [&](std::uint8_t byte) {
            output.push_back(byte);
            window[head_index & mask] = byte;
            ++head_index;
        };
        while(output.size() < expected_size) {
            int tag = read_bit();
            if(tag < 0) break;
            if(tag == 1) {
                int literal = read_bits(8);
                if(literal < 0) break;
                emit(static_cast<std::uint8_t>(literal));
            } else {
                int index = read_bits(8);
                int count = read_bits(4);
                if(index < 0 || count < 0) break;
                const std::uint32_t neg_offset = static_cast<std::uint32_t>(index) + 1;
                std::uint32_t remaining = static_cast<std::uint32_t>(count) + 1;
                while(remaining-- > 0 && output.size() < expected_size) {
                    emit(window[(head_index - neg_offset) & mask]);
                }
            }
        }
        return output;
    }

private:
    int read_bit() {
        if(static_cast<std::size_t>(byte_pos_) >= size_) return -1;
        int bit = (data_[byte_pos_] >> (7 - bit_pos_)) & 1;
        ++bit_pos_;
        if(bit_pos_ == 8) {
            bit_pos_ = 0;
            ++byte_pos_;
        }
        return bit;
    }

    int read_bits(int count) {
        int value = 0;
        for(int i = 0; i < count; ++i) {
            int bit = read_bit();
            if(bit < 0) return -1;
            value = (value << 1) | bit;
        }
        return value;
    }

    static constexpr std::uint32_t window_size_ = 256;
    const std::uint8_t* data_;
    std::size_t size_;
    int byte_pos_ = 0;
    int bit_pos_ = 0;
};


} // namespace narval
