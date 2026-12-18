#include <narval/services/gui/u8g2_font.h>

// Faithful port of the u8g2 font decoding pipeline (u8g2_font.c, BSD 2-clause,
// (c) 2016 olikraus@gmail.com). Bit order, RLE structure, signedness encoding
// and width arithmetic all mirror the original exactly — this is the code path
// that decides whether application text lands on the same pixels as on-device.

namespace narval::u8g2 {

namespace {

constexpr std::size_t kFontHeaderSize = 23;

std::uint16_t read_be16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

// LSB-first bit reader over the compressed glyph stream, matching
// u8g2_font_decode_get_unsigned_bits.
struct BitReader {
    const std::uint8_t* ptr;
    std::uint8_t bit_pos = 0;

    std::uint32_t get_unsigned(std::uint8_t count) {
        std::uint32_t value = *ptr;
        value >>= bit_pos;
        std::uint8_t next_pos = static_cast<std::uint8_t>(bit_pos + count);
        if(next_pos >= 8) {
            const std::uint8_t shift = static_cast<std::uint8_t>(8 - bit_pos);
            ++ptr;
            value |= static_cast<std::uint32_t>(*ptr) << shift;
            next_pos = static_cast<std::uint8_t>(next_pos - 8);
        }
        value &= (1u << count) - 1;
        bit_pos = next_pos;
        return value;
    }

    // Signed values are offset-encoded: value - 2^(count-1), per
    // u8g2_font_decode_get_signed_bits.
    std::int32_t get_signed(std::uint8_t count) {
        const std::int32_t raw = static_cast<std::int32_t>(get_unsigned(count));
        return raw - (1 << (count - 1));
    }
};

} // namespace

Font::Font(std::span<const std::uint8_t> data) : data_(data) {
    if(data_.size() < kFontHeaderSize) return;
    const std::uint8_t* h = data_.data();
    info_.bbx_mode = h[1];
    info_.bits_per_0 = h[2];
    info_.bits_per_1 = h[3];
    info_.bits_per_char_width = h[4];
    info_.bits_per_char_height = h[5];
    info_.bits_per_char_x = h[6];
    info_.bits_per_char_y = h[7];
    info_.bits_per_delta_x = h[8];
    info_.max_char_width = h[9];
    info_.max_char_height = h[10];
    info_.x_offset = static_cast<std::int8_t>(h[11]);
    info_.y_offset = static_cast<std::int8_t>(h[12]);
    info_.ascent_a = static_cast<std::int8_t>(h[13]);
    info_.descent_g = static_cast<std::int8_t>(h[14]);
    info_.ascent_para = static_cast<std::int8_t>(h[15]);
    info_.descent_para = static_cast<std::int8_t>(h[16]);
    info_.start_pos_upper_a = read_be16(h + 17);
    info_.start_pos_lower_a = read_be16(h + 19);
    info_.start_pos_unicode = read_be16(h + 21);
    valid_ = info_.bits_per_char_width > 0 && info_.bits_per_delta_x > 0;
}

const std::uint8_t* Font::glyph_data(std::uint16_t encoding) const {
    if(!valid_) return nullptr;
    const std::uint8_t* base = data_.data();
    const std::uint8_t* end = data_.data() + data_.size();
    const std::uint8_t* font = base + kFontHeaderSize;

    if(encoding <= 255) {
        if(encoding >= 'a') {
            font += info_.start_pos_lower_a;
        } else if(encoding >= 'A') {
            font += info_.start_pos_upper_a;
        }
        while(font + 1 < end) {
            if(font[1] == 0) break;
            if(font[0] == encoding) return font + 2;
            font += font[1];
        }
        return nullptr;
    }

    font += info_.start_pos_unicode;
    const std::uint8_t* lookup = font;
    // The unicode lookup table holds (jump offset, encoding) pairs relative to
    // the table start; skip forward while table encodings are below ours.
    for(;;) {
        if(lookup + 4 > end) return nullptr;
        const std::uint16_t jump = read_be16(lookup);
        const std::uint16_t table_encoding = read_be16(lookup + 2);
        lookup += 4;
        if(table_encoding >= encoding) {
            font += jump;
            break;
        }
    }
    for(;;) {
        if(font + 3 > end) return nullptr;
        const std::uint16_t entry = read_be16(font);
        if(entry == 0) break;
        if(entry == encoding) return font + 3;
        font += font[2];
    }
    return nullptr;
}

GlyphMetrics Font::glyph_metrics(const std::uint8_t* glyph) const {
    GlyphMetrics metrics;
    BitReader reader{glyph, 0};
    metrics.width = static_cast<std::uint8_t>(reader.get_unsigned(info_.bits_per_char_width));
    metrics.height = static_cast<std::uint8_t>(reader.get_unsigned(info_.bits_per_char_height));
    metrics.x = static_cast<std::int8_t>(reader.get_signed(info_.bits_per_char_x));
    metrics.y = static_cast<std::int8_t>(reader.get_signed(info_.bits_per_char_y));
    metrics.delta_x = static_cast<std::int8_t>(reader.get_signed(info_.bits_per_delta_x));
    return metrics;
}

std::int32_t Font::draw_glyph(
    std::int32_t x,
    std::int32_t y,
    std::uint16_t encoding,
    const std::function<void(std::int32_t, std::int32_t)>& set_pixel) const {
    const std::uint8_t* glyph = glyph_data(encoding);
    if(glyph == nullptr) return 0;

    BitReader reader{glyph, 0};
    const std::uint32_t width = reader.get_unsigned(info_.bits_per_char_width);
    const std::uint32_t height = reader.get_unsigned(info_.bits_per_char_height);
    const std::int32_t glyph_x = reader.get_signed(info_.bits_per_char_x);
    const std::int32_t glyph_y = reader.get_signed(info_.bits_per_char_y);
    const std::int32_t delta_x = reader.get_signed(info_.bits_per_delta_x);

    if(width == 0 || height == 0) return delta_x;

    const std::int32_t target_x = x + glyph_x;
    const std::int32_t target_y = y - (static_cast<std::int32_t>(height) + glyph_y);

    std::uint32_t lx = 0;
    std::uint32_t ly = 0;

    // Run-length emission mirroring u8g2_font_decode_len: each length wraps
    // across glyph rows at the width boundary before the next run continues.
    auto emit_run = [&](std::uint32_t len, bool foreground) {
        std::uint32_t remaining = len;
        while(true) {
            const std::uint32_t to_row_end = width - lx;
            const std::uint32_t count = remaining < to_row_end ? remaining : to_row_end;
            if(foreground) {
                for(std::uint32_t i = 0; i < count; ++i) {
                    set_pixel(target_x + static_cast<std::int32_t>(lx + i), target_y + static_cast<std::int32_t>(ly));
                }
            }
            if(remaining < to_row_end) break;
            remaining -= to_row_end;
            lx = 0;
            ++ly;
            if(to_row_end == 0) break;
        }
        lx += remaining;
    };

    for(;;) {
        const std::uint32_t zeros = reader.get_unsigned(info_.bits_per_0);
        const std::uint32_t ones = reader.get_unsigned(info_.bits_per_1);
        do {
            emit_run(zeros, false);
            emit_run(ones, true);
        } while(reader.get_unsigned(1) != 0);
        if(ly >= height) break;
    }
    return delta_x;
}

void Font::draw_utf8(
    std::int32_t x,
    std::int32_t y,
    std::string_view text,
    const std::function<void(std::int32_t, std::int32_t)>& set_pixel) const {
    Utf8Decoder decoder;
    for(const char ch : text) {
        const std::uint16_t encoding = decoder.next(static_cast<std::uint8_t>(ch));
        if(encoding == 0xfffe) continue;
        if(encoding == 0xffff) break;
        x += draw_glyph(x, y, encoding, set_pixel);
    }
}

std::int32_t Font::glyph_width(std::uint16_t encoding) const {
    const std::uint8_t* glyph = glyph_data(encoding);
    if(glyph == nullptr) return 0;
    BitReader reader{glyph, 0};
    reader.get_unsigned(info_.bits_per_char_width);
    reader.get_unsigned(info_.bits_per_char_height);
    reader.get_signed(info_.bits_per_char_x);
    reader.get_signed(info_.bits_per_char_y);
    return reader.get_signed(info_.bits_per_delta_x);
}

std::int32_t Font::utf8_width(std::string_view text) const {
    Utf8Decoder decoder;
    std::int32_t width = 0;
    std::int32_t last_dx = 0;
    std::uint8_t last_glyph_width = 0;
    std::int8_t last_glyph_x = 0;

    for(const char ch : text) {
        const std::uint16_t encoding = decoder.next(static_cast<std::uint8_t>(ch));
        if(encoding == 0xfffe) continue;
        if(encoding == 0xffff) break;
        const std::uint8_t* glyph = glyph_data(encoding);
        if(glyph == nullptr) {
            last_dx = 0;
            continue;
        }
        const GlyphMetrics metrics = glyph_metrics(glyph);
        last_dx = metrics.delta_x;
        last_glyph_width = metrics.width;
        last_glyph_x = metrics.x;
        width += metrics.delta_x;
    }

    // u8g2_string_width adjusts for the final glyph's ink rather than its
    // advance (issues #16/#46): trailing advance is replaced by ink width
    // plus x offset so right-aligned text hugs the edge as on-device.
    if(last_glyph_width != 0) {
        width -= last_dx;
        width += last_glyph_width;
        width += last_glyph_x;
    }
    return width;
}

std::uint16_t Utf8Decoder::next(std::uint8_t byte) {
    if(byte == 0 || byte == '\n') return 0xffff;
    if(utf8_state_ == 0) {
        if(byte >= 0xfc) {
            utf8_state_ = 5;
            byte &= 1;
        } else if(byte >= 0xf8) {
            utf8_state_ = 4;
            byte &= 3;
        } else if(byte >= 0xf0) {
            utf8_state_ = 3;
            byte &= 7;
        } else if(byte >= 0xe0) {
            utf8_state_ = 2;
            byte &= 15;
        } else if(byte >= 0xc0) {
            utf8_state_ = 1;
            byte &= 0x1f;
        } else {
            return byte;
        }
        encoding_ = byte;
        return 0xfffe;
    }
    encoding_ = static_cast<std::uint16_t>(encoding_ << 6);
    byte &= 0x3f;
    encoding_ = static_cast<std::uint16_t>(encoding_ | byte);
    --utf8_state_;
    if(utf8_state_ != 0) return 0xfffe;
    if(encoding_ == 0xfffe || encoding_ == 0xffff) return 0xffff;
    return encoding_;
}

void Utf8Decoder::reset() {
    utf8_state_ = 0;
    encoding_ = 0;
}

} // namespace narval::u8g2
