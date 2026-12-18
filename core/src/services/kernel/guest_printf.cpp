#include <narval/services/kernel/guest_printf.h>

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <narval/memory/guest_string.h>

namespace narval {
namespace {

// Pulls successive variadic arguments, 32 or 64 bits at a time.
class ArgSource {
public:
    using Read32 = std::function<Result<std::uint32_t>(std::uint32_t)>;

    // `position` counts 4-byte units; 64-bit values align it to even.
    ArgSource(Read32 read, std::uint32_t position) : read_(std::move(read)), position_(position) {}

    Result<std::uint32_t> next32() { return read_(position_++); }

    Result<std::uint64_t> next64() {
        if(position_ & 1u) ++position_;
        auto low = read_(position_++);
        if(!low) return Result<std::uint64_t>::failure(low.error());
        auto high = read_(position_++);
        if(!high) return Result<std::uint64_t>::failure(high.error());
        return Result<std::uint64_t>::success(
            (static_cast<std::uint64_t>(high.value()) << 32) | low.value());
    }

private:
    Read32 read_;
    std::uint32_t position_;
};

enum Flag : unsigned {
    kZeroPad = 1u << 0,
    kLeft = 1u << 1,
    kPlus = 1u << 2,
    kSpace = 1u << 3,
    kHash = 1u << 4,
    kUpper = 1u << 5,
    kChar = 1u << 6,
    kShort = 1u << 7,
    kLong = 1u << 8,
    kLongLong = 1u << 9,
    kPrecision = 1u << 10,
    kAdaptExp = 1u << 11,
};

constexpr std::size_t kNumberBuffer = 32;

// Emits `reversed` back to front with space padding to `width` — the
// printf_tiny output stage every numeric conversion funnels through.
void emit_reversed(std::string& out, const std::string& reversed, unsigned width, unsigned flags) {
    const std::size_t start = out.size();
    if(!(flags & kLeft) && !(flags & kZeroPad)) {
        for(std::size_t i = reversed.size(); i < width; ++i) out.push_back(' ');
    }
    out.append(reversed.rbegin(), reversed.rend());
    if(flags & kLeft) {
        while(out.size() - start < width) out.push_back(' ');
    }
}

void format_integer(
    std::string& out, std::uint64_t value, bool negative, unsigned base,
    unsigned precision, unsigned width, unsigned flags) {
    std::string buf;
    if(value == 0) flags &= ~kHash;
    if(!(flags & kPrecision) || value != 0) {
        do {
            const unsigned digit = static_cast<unsigned>(value % base);
            buf.push_back(static_cast<char>(digit < 10 ? '0' + digit : (flags & kUpper ? 'A' : 'a') + digit - 10));
            value /= base;
        } while(value != 0 && buf.size() < kNumberBuffer);
    }
    if(!(flags & kLeft)) {
        if(width && (flags & kZeroPad) && (negative || (flags & (kPlus | kSpace)))) --width;
        while(buf.size() < precision && buf.size() < kNumberBuffer) buf.push_back('0');
        while((flags & kZeroPad) && buf.size() < width && buf.size() < kNumberBuffer) buf.push_back('0');
    }
    if(flags & kHash) {
        // The prefix eats into zero padding instead of widening the field.
        if(!(flags & kPrecision) && !buf.empty() && (buf.size() == precision || buf.size() == width)) {
            buf.pop_back();
            if(!buf.empty() && base == 16) buf.pop_back();
        }
        if(buf.size() < kNumberBuffer) {
            if(base == 16) buf.push_back(flags & kUpper ? 'X' : 'x');
            else if(base == 2) buf.push_back('b');
        }
        if(buf.size() < kNumberBuffer) buf.push_back('0');
    }
    if(buf.size() < kNumberBuffer) {
        if(negative) buf.push_back('-');
        else if(flags & kPlus) buf.push_back('+');
        else if(flags & kSpace) buf.push_back(' ');
    }
    emit_reversed(out, buf, width, flags);
}

void format_exponential(std::string& out, double value, unsigned precision, unsigned width, unsigned flags);

void format_fixed(std::string& out, double value, unsigned precision, unsigned width, unsigned flags) {
    static constexpr double kPow10[] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000};
    if(std::isnan(value)) return emit_reversed(out, "nan", width, flags);
    if(value == -INFINITY) return emit_reversed(out, "fni-", width, flags);
    if(value == INFINITY) return emit_reversed(out, flags & kPlus ? "fni+" : "fni", width, flags);
    // Firmware switches to exponent form past 1e9 instead of printing every digit.
    if(value > 1e9 || value < -1e9) return format_exponential(out, value, precision, width, flags);

    const bool negative = value < 0;
    if(negative) value = -value;
    if(!(flags & kPrecision)) precision = 6;
    std::string buf;
    while(buf.size() < kNumberBuffer && precision > 9) {
        buf.push_back('0');
        --precision;
    }
    int whole = static_cast<int>(value);
    const double scaled = (value - whole) * kPow10[precision];
    unsigned long frac = static_cast<unsigned long>(scaled);
    const double diff = scaled - static_cast<double>(frac);
    if(diff > 0.5) {
        ++frac;
        if(frac >= kPow10[precision]) {
            frac = 0;
            ++whole;
        }
    } else if(diff < 0.5) {
    } else if(frac == 0 || (frac & 1u)) {
        ++frac;
    }
    if(precision == 0) {
        const double rest = value - static_cast<double>(whole);
        if((!(rest < 0.5) || rest > 0.5) && (whole & 1)) ++whole;
    } else {
        unsigned count = precision;
        while(buf.size() < kNumberBuffer) {
            --count;
            buf.push_back(static_cast<char>('0' + frac % 10));
            if(!(frac /= 10)) break;
        }
        while(buf.size() < kNumberBuffer && count-- > 0) buf.push_back('0');
        if(buf.size() < kNumberBuffer) buf.push_back('.');
    }
    while(buf.size() < kNumberBuffer) {
        buf.push_back(static_cast<char>('0' + whole % 10));
        if(!(whole /= 10)) break;
    }
    if(!(flags & kLeft) && (flags & kZeroPad)) {
        if(width && (negative || (flags & (kPlus | kSpace)))) --width;
        while(buf.size() < width && buf.size() < kNumberBuffer) buf.push_back('0');
    }
    if(buf.size() < kNumberBuffer) {
        if(negative) buf.push_back('-');
        else if(flags & kPlus) buf.push_back('+');
        else if(flags & kSpace) buf.push_back(' ');
    }
    emit_reversed(out, buf, width, flags);
}

void format_exponential(std::string& out, double value, unsigned precision, unsigned width, unsigned flags) {
    if(std::isnan(value) || std::isinf(value)) return format_fixed(out, value, precision, width, flags);
    const bool negative = value < 0;
    if(negative) value = -value;
    if(!(flags & kPrecision)) precision = 6;

    // Decimal exponent by the same log2-based estimate the firmware uses, so
    // borderline values land on the same exponent.
    std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    int exp2 = static_cast<int>((bits >> 52) & 0x7ff) - 1023;
    bits = (bits & ((1ull << 52) - 1)) | (1023ull << 52);
    const double mantissa = std::bit_cast<double>(bits);
    int expval = static_cast<int>(0.1760912590558 + exp2 * 0.301029995663981 + (mantissa - 1.5) * 0.289529654602168);
    exp2 = static_cast<int>(expval * 3.321928094887362 + 0.5);
    const double z = expval * 2.302585092994046 - exp2 * 0.6931471805599453;
    const double z2 = z * z;
    double scale = std::bit_cast<double>(static_cast<std::uint64_t>(exp2 + 1023) << 52);
    scale *= 1 + 2 * z / (2 - z + (z2 / (6 + (z2 / (10 + z2 / 14)))));
    if(value < scale) {
        --expval;
        scale /= 10;
    }

    unsigned minwidth = (expval < 100 && expval > -100) ? 4u : 5u;
    if(flags & kAdaptExp) {
        if(value >= 1e-4 && value < 1e6) {
            precision = static_cast<int>(precision) > expval ? static_cast<unsigned>(static_cast<int>(precision) - expval - 1) : 0u;
            flags |= kPrecision;
            minwidth = 0;
            expval = 0;
        } else if(precision > 0 && (flags & kPrecision)) {
            --precision;
        }
    }
    unsigned fwidth = width > minwidth ? width - minwidth : 0u;
    if((flags & kLeft) && minwidth) fwidth = 0;
    if(expval) value /= scale;

    const std::size_t start = out.size();
    format_fixed(out, negative ? -value : value, precision, fwidth, flags & ~kAdaptExp);
    if(minwidth) {
        out.push_back(flags & kUpper ? 'E' : 'e');
        format_integer(out, static_cast<std::uint64_t>(expval < 0 ? -expval : expval), expval < 0, 10, 0, minwidth - 1, kZeroPad | kPlus);
        if(flags & kLeft) {
            while(out.size() - start < width) out.push_back(' ');
        }
    }
}

unsigned parse_number(const std::string& fmt, std::size_t& i) {
    unsigned value = 0;
    while(i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') value = value * 10 + static_cast<unsigned>(fmt[i++] - '0');
    return value;
}

Result<std::string> format_with(ApiInvocation& invocation, GuestPtr format_ptr, ArgSource args) {
    auto format = read_guest_cstring(invocation.memory(), format_ptr);
    if(!format) return Result<std::string>::failure(format.error());
    const std::string& fmt = format.value();
    std::string out;

    auto fail = [](const Error& error) { return Result<std::string>::failure(error); };

    std::size_t i = 0;
    while(i < fmt.size()) {
        if(fmt[i] != '%') {
            out.push_back(fmt[i++]);
            continue;
        }
        ++i;

        unsigned flags = 0;
        for(bool more = true; more && i < fmt.size();) {
            switch(fmt[i]) {
            case '0': flags |= kZeroPad; ++i; break;
            case '-': flags |= kLeft; ++i; break;
            case '+': flags |= kPlus; ++i; break;
            case ' ': flags |= kSpace; ++i; break;
            case '#': flags |= kHash; ++i; break;
            default: more = false; break;
            }
        }

        unsigned width = 0;
        if(i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') {
            width = parse_number(fmt, i);
        } else if(i < fmt.size() && fmt[i] == '*') {
            auto w = args.next32();
            if(!w) return fail(w.error());
            const auto signed_width = static_cast<std::int32_t>(w.value());
            if(signed_width < 0) {
                flags |= kLeft;
                width = static_cast<unsigned>(-static_cast<std::int64_t>(signed_width));
            } else {
                width = static_cast<unsigned>(signed_width);
            }
            ++i;
        }

        unsigned precision = 0;
        if(i < fmt.size() && fmt[i] == '.') {
            flags |= kPrecision;
            ++i;
            if(i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') {
                precision = parse_number(fmt, i);
            } else if(i < fmt.size() && fmt[i] == '*') {
                auto p = args.next32();
                if(!p) return fail(p.error());
                const auto signed_precision = static_cast<std::int32_t>(p.value());
                precision = signed_precision > 0 ? static_cast<unsigned>(signed_precision) : 0u;
                ++i;
            }
        }

        // ILP32: long, size_t and ptrdiff_t are 32-bit; intmax_t is 64-bit.
        if(i < fmt.size()) {
            switch(fmt[i]) {
            case 'l':
                flags |= kLong;
                if(++i < fmt.size() && fmt[i] == 'l') {
                    flags |= kLongLong;
                    ++i;
                }
                break;
            case 'h':
                flags |= kShort;
                if(++i < fmt.size() && fmt[i] == 'h') {
                    flags |= kChar;
                    ++i;
                }
                break;
            case 't':
            case 'z':
                flags |= kLong;
                ++i;
                break;
            case 'j':
                flags |= kLongLong;
                ++i;
                break;
            default:
                break;
            }
        }
        if(i >= fmt.size()) break;

        const char conversion = fmt[i++];
        switch(conversion) {
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o':
        case 'b': {
            unsigned base = 10;
            if(conversion == 'x' || conversion == 'X') base = 16;
            else if(conversion == 'o') base = 8;
            else if(conversion == 'b') base = 2;
            else flags &= ~kHash;
            if(conversion == 'X') flags |= kUpper;
            const bool is_signed = conversion == 'd' || conversion == 'i';
            if(!is_signed) flags &= ~(kPlus | kSpace);
            if(flags & kPrecision) flags &= ~kZeroPad;

            std::uint64_t magnitude = 0;
            bool negative = false;
            if(flags & kLongLong) {
                auto raw = args.next64();
                if(!raw) return fail(raw.error());
                if(is_signed) {
                    const auto value = static_cast<std::int64_t>(raw.value());
                    negative = value < 0;
                    magnitude = negative ? 0 - raw.value() : raw.value();
                } else {
                    magnitude = raw.value();
                }
            } else {
                auto raw = args.next32();
                if(!raw) return fail(raw.error());
                std::uint32_t bits = raw.value();
                if(is_signed) {
                    std::int32_t value = static_cast<std::int32_t>(bits);
                    if(flags & kChar) value = static_cast<std::int8_t>(bits);
                    else if(flags & kShort) value = static_cast<std::int16_t>(bits);
                    negative = value < 0;
                    magnitude = negative ? 0 - static_cast<std::int64_t>(value) : static_cast<std::uint64_t>(value);
                } else {
                    if(!(flags & kLong) && (flags & kChar)) bits &= 0xffu;
                    else if(!(flags & kLong) && (flags & kShort)) bits &= 0xffffu;
                    magnitude = bits;
                }
            }
            format_integer(out, magnitude, negative, base, precision, width, flags);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            auto raw = args.next64();
            if(!raw) return fail(raw.error());
            const double value = std::bit_cast<double>(raw.value());
            if(conversion == 'F' || conversion == 'E' || conversion == 'G') flags |= kUpper;
            if(conversion == 'f' || conversion == 'F') {
                format_fixed(out, value, precision, width, flags);
            } else {
                if(conversion == 'g' || conversion == 'G') flags |= kAdaptExp;
                format_exponential(out, value, precision, width, flags);
            }
            break;
        }
        case 'c': {
            auto raw = args.next32();
            if(!raw) return fail(raw.error());
            unsigned length = 1;
            if(!(flags & kLeft)) {
                while(length++ < width) out.push_back(' ');
            }
            out.push_back(static_cast<char>(raw.value() & 0xffu));
            if(flags & kLeft) {
                while(length++ < width) out.push_back(' ');
            }
            break;
        }
        case 's': {
            auto ptr = args.next32();
            if(!ptr) return fail(ptr.error());
            std::string value = "(null)";
            if(ptr.value() != 0) {
                auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
                if(!text) return fail(text.error());
                value = std::move(text.value());
            }
            if((flags & kPrecision) && value.size() > precision) value.resize(precision);
            if(!(flags & kLeft)) {
                for(std::size_t n = value.size(); n < width; ++n) out.push_back(' ');
            }
            out += value;
            if(flags & kLeft) {
                for(std::size_t n = value.size(); n < width; ++n) out.push_back(' ');
            }
            break;
        }
        case 'p': {
            // Firmware %p: eight uppercase zero-padded hex digits, no 0x.
            auto raw = args.next32();
            if(!raw) return fail(raw.error());
            format_integer(out, raw.value(), false, 16, precision, 8, flags | kZeroPad | kUpper);
            break;
        }
        default:
            // '%%' and unknown conversions both print the character itself.
            out.push_back(conversion);
            break;
        }
    }

    if(std::getenv("NARVAL_TRACE_PRINTF") != nullptr) {
        std::fprintf(stderr, "[printf] \"%s\" -> \"%s\"\n", fmt.c_str(), out.c_str());
    }
    return Result<std::string>::success(std::move(out));
}

} // namespace

Result<std::string> format_guest_printf(
    ApiInvocation& invocation,
    GuestPtr format_ptr,
    std::size_t first_vararg) {
    ArgSource args(
        [&invocation](std::uint32_t slot) { return invocation.arg32(slot); },
        static_cast<std::uint32_t>(first_vararg));
    return format_with(invocation, format_ptr, std::move(args));
}

Result<std::string> format_guest_vprintf(
    ApiInvocation& invocation,
    GuestPtr format_ptr,
    GuestPtr va_list) {
    // The va_list cursor is 4-aligned; its 8-byte alignment for 64-bit
    // values is absolute, so count positions from address zero.
    const std::uint32_t base = va_list.value & ~3u;
    ArgSource args(
        [&invocation](std::uint32_t position) { return invocation.memory().read_u32(GuestPtr{position * 4u}); },
        base / 4u);
    return format_with(invocation, format_ptr, std::move(args));
}

} // namespace narval
