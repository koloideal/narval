#include <narval/services/guest_printf.h>

#include <algorithm>
#include <cctype>
#include <narval/memory/guest_string.h>

namespace narval {
namespace {

Result<std::uint32_t> required_arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

std::string pad_number(std::string digits, bool negative, int width, bool zero_pad, bool left_align) {
    std::string value = negative ? "-" + digits : digits;
    if(width <= 0 || value.size() >= static_cast<std::size_t>(width)) return value;
    const std::size_t padding = static_cast<std::size_t>(width) - value.size();
    if(left_align) return value + std::string(padding, ' ');
    if(zero_pad) {
        if(negative) return "-" + std::string(padding, '0') + digits;
        return std::string(padding, '0') + value;
    }
    return std::string(padding, ' ') + value;
}

std::string unsigned_digits(std::uint32_t value, unsigned base, bool uppercase) {
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    if(value == 0) return "0";
    std::string output;
    while(value != 0) {
        output.push_back(digits[value % base]);
        value /= base;
    }
    std::reverse(output.begin(), output.end());
    return output;
}

Result<std::string> format_guest_printf_impl(ApiInvocation& invocation, GuestPtr format_ptr, std::size_t first_vararg) {
    auto format = read_guest_cstring(invocation.memory(), format_ptr);
    if(!format) return Result<std::string>::failure(format.error());

    std::string output;
    std::size_t next_arg = first_vararg;
    const std::string& fmt = format.value();
    for(std::size_t i = 0; i < fmt.size(); ++i) {
        if(fmt[i] != '%') {
            output.push_back(fmt[i]);
            continue;
        }
        if(i + 1 >= fmt.size()) {
            output.push_back('%');
            break;
        }
        ++i;
        if(fmt[i] == '%') {
            output.push_back('%');
            continue;
        }

        bool left_align = false;
        bool zero_pad = false;
        bool show_sign = false;
        bool space_sign = false;
        bool alternate = false;
        bool consumed_flag = true;
        while(consumed_flag && i < fmt.size()) {
            switch(fmt[i]) {
            case '-': left_align = true; break;
            case '0': zero_pad = true; break;
            case '+': show_sign = true; break;
            case ' ': space_sign = true; break;
            case '#': alternate = true; break;
            default: consumed_flag = false; --i; break;
            }
            if(consumed_flag) ++i;
        }

        int width = 0;
        while(i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) {
            width = width * 10 + (fmt[i] - '0');
            ++i;
        }
        int precision = -1;
        if(i < fmt.size() && fmt[i] == '.') {
            ++i;
            precision = 0;
            while(i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) {
                precision = precision * 10 + (fmt[i] - '0');
                ++i;
            }
        }
        while(i < fmt.size() && (fmt[i] == 'h' || fmt[i] == 'l' || fmt[i] == 'z' || fmt[i] == 't')) {
            ++i;
        }
        if(i >= fmt.size()) break;

        const char conversion = fmt[i];
        if(conversion == 's') {
            auto ptr = required_arg(invocation, next_arg++);
            if(!ptr) return Result<std::string>::failure(ptr.error());
            std::string value;
            if(ptr.value() != 0) {
                auto guest_value = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
                if(!guest_value) return Result<std::string>::failure(guest_value.error());
                value = std::move(guest_value.value());
            } else {
                value = "(null)";
            }
            if(precision >= 0 && value.size() > static_cast<std::size_t>(precision)) {
                value.resize(static_cast<std::size_t>(precision));
            }
            if(width > 0 && value.size() < static_cast<std::size_t>(width)) {
                const std::size_t padding = static_cast<std::size_t>(width) - value.size();
                value = left_align ? value + std::string(padding, ' ') : std::string(padding, ' ') + value;
            }
            output += value;
            continue;
        }
        if(conversion == 'c') {
            auto value = required_arg(invocation, next_arg++);
            if(!value) return Result<std::string>::failure(value.error());
            output.push_back(static_cast<char>(value.value() & 0xffu));
            continue;
        }

        auto raw = required_arg(invocation, next_arg++);
        if(!raw) return Result<std::string>::failure(raw.error());
        const std::uint32_t argument = raw.value();
        bool negative = false;
        std::string digits;
        std::string prefix;
        switch(conversion) {
        case 'd':
        case 'i': {
            const std::int32_t signed_value = static_cast<std::int32_t>(argument);
            negative = signed_value < 0;
            const std::uint32_t magnitude = negative
                ? static_cast<std::uint32_t>(-(static_cast<std::int64_t>(signed_value)))
                : static_cast<std::uint32_t>(signed_value);
            digits = unsigned_digits(magnitude, 10, false);
            if(!negative && show_sign) prefix = "+";
            else if(!negative && space_sign) prefix = " ";
            break;
        }
        case 'u':
            digits = unsigned_digits(argument, 10, false);
            break;
        case 'x':
        case 'X':
            digits = unsigned_digits(argument, 16, conversion == 'X');
            if(alternate && argument != 0) prefix = conversion == 'X' ? "0X" : "0x";
            break;
        case 'o':
            digits = unsigned_digits(argument, 8, false);
            if(alternate) prefix = "0";
            break;
        case 'p':
            digits = unsigned_digits(argument, 16, false);
            prefix = "0x";
            break;
        default: {
            std::string unsupported;
            unsupported.push_back('%');
            unsupported.push_back(conversion);
            output += unsupported;
            continue;
        }
        }

        std::string formatted = pad_number(digits, negative, width, zero_pad, left_align);
        if(!prefix.empty()) {
            if(negative) {
                formatted.insert(1, prefix);
            } else if(width > 0 && !zero_pad && formatted.size() > digits.size()) {
                const auto pos = formatted.find(digits);
                formatted.insert(pos, prefix);
            } else {
                formatted = prefix + formatted;
            }
        }
        output += formatted;
    }
    return Result<std::string>::success(std::move(output));
}

} // namespace

Result<std::string> format_guest_printf(
    ApiInvocation& invocation,
    GuestPtr format_ptr,
    std::size_t first_vararg) {
    return format_guest_printf_impl(invocation, format_ptr, first_vararg);
}

} // namespace narval
