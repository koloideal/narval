#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

// Pixel-exact reimplementation of the u8g2 bitmap font decoder, ported from
// u8g2_font.c (BSD 2-clause, (c) 2016 olikraus@gmail.com) as linked by the
// Flipper Zero firmware. Text identity is a hard compatibility requirement:
// applications lay out UI using canvas_string_width against these exact glyph
// metrics, so any deviation in advance widths or baseline placement shows up
// as overlapping or misplaced text on real apps.
namespace narval::u8g2 {

struct FontInfo {
    std::uint8_t bbx_mode = 0;
    std::uint8_t bits_per_0 = 0;
    std::uint8_t bits_per_1 = 0;
    std::uint8_t bits_per_char_width = 0;
    std::uint8_t bits_per_char_height = 0;
    std::uint8_t bits_per_char_x = 0;
    std::uint8_t bits_per_char_y = 0;
    std::uint8_t bits_per_delta_x = 0;
    std::uint8_t max_char_width = 0;
    std::uint8_t max_char_height = 0;
    std::int8_t x_offset = 0;
    std::int8_t y_offset = 0;
    std::int8_t ascent_a = 0;
    std::int8_t descent_g = 0;
    std::int8_t ascent_para = 0;
    std::int8_t descent_para = 0;
    std::uint16_t start_pos_upper_a = 0;
    std::uint16_t start_pos_lower_a = 0;
    std::uint16_t start_pos_unicode = 0;
};

struct GlyphMetrics {
    std::uint8_t width = 0;
    std::uint8_t height = 0;
    std::int8_t x = 0;
    std::int8_t y = 0;
    std::int8_t delta_x = 0;
};

class Font {
public:
    explicit Font(std::span<const std::uint8_t> data);

    const FontInfo& info() const { return info_; }
    bool valid() const { return valid_; }

    // Points into the font data at the glyph's compressed bitmap, or nullptr
    // when the encoding is absent — matching u8g2_font_get_glyph_data.
    const std::uint8_t* glyph_data(std::uint16_t encoding) const;

    GlyphMetrics glyph_metrics(const std::uint8_t* glyph) const;

    // Renders one glyph with the baseline semantics of u8g2_font_decode_glyph:
    // (x, y) is the pen position on the baseline, the bitmap is placed at
    // x + glyph.x horizontally and y - (height + glyph.y) vertically. Pixels
    // are emitted as horizontal foreground runs via the callback; background
    // runs are skipped because Flipper always uses transparent font mode.
    // Returns the delta_x advance exactly as u8g2 does.
    std::int32_t draw_glyph(
        std::int32_t x,
        std::int32_t y,
        std::uint16_t encoding,
        const std::function<void(std::int32_t x, std::int32_t y)>& set_pixel) const;

    // u8g2_DrawUTF8 pen walk: draws the string, returning nothing; positioning
    // is exactly the sequence of per-glyph advances.
    void draw_utf8(
        std::int32_t x,
        std::int32_t y,
        std::string_view text,
        const std::function<void(std::int32_t x, std::int32_t y)>& set_pixel) const;

    // u8g2_GetUTF8Width: sum of per-glyph delta_x, with the final glyph's
    // advance replaced by its ink width plus x offset (u8g2 issue #16/#46).
    std::int32_t utf8_width(std::string_view text) const;

    // u8g2_GetGlyphWidth — delta_x of a single glyph, 0 when absent.
    std::int32_t glyph_width(std::uint16_t encoding) const;

    // Reference ascent/descent in the default TEXT height mode.
    std::int32_t ascent() const { return info_.ascent_a; }
    std::int32_t descent() const { return info_.descent_g; }
    std::int32_t max_char_height() const { return info_.max_char_height; }

private:
    std::span<const std::uint8_t> data_;
    FontInfo info_;
    bool valid_ = false;
};

// UTF-8 decoding state machine equivalent to u8x8_utf8_next: returns the
// codepoint, 0xfffe while mid-sequence, 0xffff on terminator/invalid input.
class Utf8Decoder {
public:
    std::uint16_t next(std::uint8_t byte);
    void reset();

private:
    std::uint8_t utf8_state_ = 0;
    std::uint16_t encoding_ = 0;
};

} // namespace narval::u8g2
