#include <narval/services/libc_service.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <narval/memory/guest_string.h>
#include <sstream>
#include <vector>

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

Result<std::string> format_guest_printf(ApiInvocation& invocation, GuestPtr format_ptr, std::size_t first_vararg) {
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

LibcService::LibcService(GuestHeap& heap) : heap_(&heap) {}

Result<void> LibcService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (LibcService::*)(ApiInvocation&)> handlers[] = {
        {"malloc", &LibcService::malloc},
        {"calloc", &LibcService::calloc},
        {"realloc", &LibcService::realloc},
        {"free", &LibcService::free},
        {"memset", &LibcService::memset},
        {"memcpy", &LibcService::memcpy},
        {"memmove", &LibcService::memmove},
        {"memcmp", &LibcService::memcmp},
        {"memchr", &LibcService::memchr},
        {"strlen", &LibcService::strlen},
        {"strcmp", &LibcService::strcmp},
        {"strncmp", &LibcService::strncmp},
        {"strcpy", &LibcService::strcpy},
        {"strncpy", &LibcService::strncpy},
        {"strcat", &LibcService::strcat},
        {"strchr", &LibcService::strchr},
        {"strrchr", &LibcService::strrchr},
        {"strstr", &LibcService::strstr},
        {"strdup", &LibcService::strdup},
        {"atoi", &LibcService::atoi},
        {"abs", &LibcService::abs},
        {"rand", &LibcService::rand},
        {"snprintf", &LibcService::snprintf},
        {"__wrap_snprintf", &LibcService::snprintf},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> LibcService::malloc(ApiInvocation& invocation) {
    auto size = required_arg(invocation, 0);
    if(!size) return Result<void>::failure(size.error());
    auto allocated = heap_->allocate(size.value(), 8);
    invocation.set_result_u32(allocated ? allocated.value().value : 0);
    return Result<void>::success();
}

Result<void> LibcService::calloc(ApiInvocation& invocation) {
    auto count = required_arg(invocation, 0);
    if(!count) return Result<void>::failure(count.error());
    auto size = required_arg(invocation, 1);
    if(!size) return Result<void>::failure(size.error());
    auto allocated = heap_->allocate_zeroed(count.value(), size.value());
    invocation.set_result_u32(allocated ? allocated.value().value : 0);
    return Result<void>::success();
}

Result<void> LibcService::realloc(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto size = required_arg(invocation, 1);
    if(!size) return Result<void>::failure(size.error());
    auto allocated = heap_->reallocate(GuestPtr{ptr.value()}, size.value());
    invocation.set_result_u32(allocated ? allocated.value().value : 0);
    return Result<void>::success();
}

Result<void> LibcService::free(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto freed = heap_->free(GuestPtr{ptr.value()});
    if(!freed) return freed;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LibcService::memset(ApiInvocation& invocation) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto value = required_arg(invocation, 1);
    if(!value) return Result<void>::failure(value.error());
    auto size = required_arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    const std::vector<std::byte> bytes(size.value(), static_cast<std::byte>(value.value() & 0xffu));
    auto written = invocation.memory().write(GuestPtr{dest.value()}, bytes);
    if(!written) return written;
    invocation.set_result_u32(dest.value());
    return Result<void>::success();
}

Result<void> LibcService::memcpy(ApiInvocation& invocation) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto src = required_arg(invocation, 1);
    if(!src) return Result<void>::failure(src.error());
    auto size = required_arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    auto bytes = invocation.memory().read(GuestPtr{src.value()}, size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    auto written = invocation.memory().write(GuestPtr{dest.value()}, bytes.value());
    if(!written) return written;
    invocation.set_result_u32(dest.value());
    return Result<void>::success();
}

Result<void> LibcService::memmove(ApiInvocation& invocation) {
    return memcpy(invocation);
}

Result<void> LibcService::memcmp(ApiInvocation& invocation) {
    auto lhs = required_arg(invocation, 0);
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = required_arg(invocation, 1);
    if(!rhs) return Result<void>::failure(rhs.error());
    auto size = required_arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    auto lhs_bytes = invocation.memory().read(GuestPtr{lhs.value()}, size.value());
    if(!lhs_bytes) return Result<void>::failure(lhs_bytes.error());
    auto rhs_bytes = invocation.memory().read(GuestPtr{rhs.value()}, size.value());
    if(!rhs_bytes) return Result<void>::failure(rhs_bytes.error());
    std::int32_t result = 0;
    for(std::size_t i = 0; i < size.value(); ++i) {
        const auto l = static_cast<unsigned char>(lhs_bytes.value()[i]);
        const auto r = static_cast<unsigned char>(rhs_bytes.value()[i]);
        if(l != r) {
            result = static_cast<std::int32_t>(l) - static_cast<std::int32_t>(r);
            break;
        }
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(result));
    return Result<void>::success();
}

namespace {

Result<std::string> read_string_arg(ApiInvocation& invocation, std::size_t index) {
    auto ptr = required_arg(invocation, index);
    if(!ptr) return Result<std::string>::failure(ptr.error());
    if(ptr.value() == 0) return Result<std::string>::success(std::string{});
    return read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
}

Result<void> write_bytes_result(
    ApiInvocation& invocation,
    std::uint32_t dest,
    const std::vector<std::byte>& bytes,
    std::uint32_t result_value) {
    auto written = invocation.memory().write(GuestPtr{dest}, bytes);
    if(!written) return written;
    invocation.set_result_u32(result_value);
    return Result<void>::success();
}

} // namespace

Result<void> LibcService::memchr(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto value = required_arg(invocation, 1);
    if(!value) return Result<void>::failure(value.error());
    auto size = required_arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    auto bytes = invocation.memory().read(GuestPtr{ptr.value()}, size.value());
    if(!bytes) return Result<void>::failure(bytes.error());
    const std::byte needle = static_cast<std::byte>(value.value() & 0xffu);
    for(std::size_t i = 0; i < bytes.value().size(); ++i) {
        if(bytes.value()[i] == needle) {
            invocation.set_result_u32(ptr.value() + static_cast<std::uint32_t>(i));
            return Result<void>::success();
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LibcService::strlen(ApiInvocation& invocation) {
    auto str = read_string_arg(invocation, 0);
    if(!str) return Result<void>::failure(str.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(str.value().size()));
    return Result<void>::success();
}

Result<void> LibcService::strcmp(ApiInvocation& invocation) {
    auto lhs = read_string_arg(invocation, 0);
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_arg(invocation, 1);
    if(!rhs) return Result<void>::failure(rhs.error());
    const int cmp = lhs.value().compare(rhs.value());
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

Result<void> LibcService::strncmp(ApiInvocation& invocation) {
    auto lhs = read_string_arg(invocation, 0);
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_arg(invocation, 1);
    if(!rhs) return Result<void>::failure(rhs.error());
    auto count = required_arg(invocation, 2);
    if(!count) return Result<void>::failure(count.error());
    const std::string a = lhs.value().substr(0, count.value());
    const std::string b = rhs.value().substr(0, count.value());
    const int cmp = a.compare(b);
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

Result<void> LibcService::strcpy(ApiInvocation& invocation) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto src = read_string_arg(invocation, 1);
    if(!src) return Result<void>::failure(src.error());
    std::vector<std::byte> bytes(src.value().size() + 1);
    std::memcpy(bytes.data(), src.value().data(), src.value().size() + 1);
    return write_bytes_result(invocation, dest.value(), bytes, dest.value());
}

Result<void> LibcService::strncpy(ApiInvocation& invocation) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto src = read_string_arg(invocation, 1);
    if(!src) return Result<void>::failure(src.error());
    auto count = required_arg(invocation, 2);
    if(!count) return Result<void>::failure(count.error());
    std::vector<std::byte> bytes(count.value(), std::byte{0});
    const std::size_t copied = std::min<std::size_t>(src.value().size(), count.value());
    std::memcpy(bytes.data(), src.value().data(), copied);
    return write_bytes_result(invocation, dest.value(), bytes, dest.value());
}

Result<void> LibcService::strcat(ApiInvocation& invocation) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto existing = read_guest_cstring(invocation.memory(), GuestPtr{dest.value()});
    if(!existing) return Result<void>::failure(existing.error());
    auto suffix = read_string_arg(invocation, 1);
    if(!suffix) return Result<void>::failure(suffix.error());
    std::vector<std::byte> bytes(suffix.value().size() + 1);
    std::memcpy(bytes.data(), suffix.value().data(), suffix.value().size() + 1);
    const std::uint32_t tail = dest.value() + static_cast<std::uint32_t>(existing.value().size());
    return write_bytes_result(invocation, tail, bytes, dest.value());
}

Result<void> LibcService::strchr(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto str = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!str) return Result<void>::failure(str.error());
    auto chr = required_arg(invocation, 1);
    if(!chr) return Result<void>::failure(chr.error());
    const char needle = static_cast<char>(chr.value() & 0xffu);
    const auto position = str.value().find(needle);
    if(needle == '\0') {
        invocation.set_result_u32(ptr.value() + static_cast<std::uint32_t>(str.value().size()));
    } else if(position != std::string::npos) {
        invocation.set_result_u32(ptr.value() + static_cast<std::uint32_t>(position));
    } else {
        invocation.set_result_u32(0);
    }
    return Result<void>::success();
}

Result<void> LibcService::strrchr(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto str = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!str) return Result<void>::failure(str.error());
    auto chr = required_arg(invocation, 1);
    if(!chr) return Result<void>::failure(chr.error());
    const char needle = static_cast<char>(chr.value() & 0xffu);
    const auto position = str.value().rfind(needle);
    if(position != std::string::npos) {
        invocation.set_result_u32(ptr.value() + static_cast<std::uint32_t>(position));
    } else if(needle == '\0') {
        invocation.set_result_u32(ptr.value());
    } else {
        invocation.set_result_u32(0);
    }
    return Result<void>::success();
}

Result<void> LibcService::strstr(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto haystack = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!haystack) return Result<void>::failure(haystack.error());
    auto needle = read_string_arg(invocation, 1);
    if(!needle) return Result<void>::failure(needle.error());
    const auto position = haystack.value().find(needle.value());
    invocation.set_result_u32(position == std::string::npos
        ? 0
        : ptr.value() + static_cast<std::uint32_t>(position));
    return Result<void>::success();
}

Result<void> LibcService::strdup(ApiInvocation& invocation) {
    auto str = read_string_arg(invocation, 0);
    if(!str) return Result<void>::failure(str.error());
    const std::size_t size = str.value().size() + 1;
    auto allocation = heap_->allocate(size, 4);
    if(!allocation) return Result<void>::failure(allocation.error());
    std::vector<std::byte> bytes(size);
    std::memcpy(bytes.data(), str.value().data(), str.value().size());
    bytes[size - 1] = std::byte{0};
    auto written = invocation.memory().write(allocation.value(), bytes);
    if(!written) return written;
    invocation.set_result_u32(allocation.value().value);
    return Result<void>::success();
}

Result<void> LibcService::atoi(ApiInvocation& invocation) {
    auto str = read_string_arg(invocation, 0);
    if(!str) return Result<void>::failure(str.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(std::atoi(str.value().c_str())));
    return Result<void>::success();
}

Result<void> LibcService::abs(ApiInvocation& invocation) {
    auto value = required_arg(invocation, 0);
    if(!value) return Result<void>::failure(value.error());
    const std::int32_t signed_value = static_cast<std::int32_t>(value.value());
    invocation.set_result_u32(static_cast<std::uint32_t>(std::abs(signed_value)));
    return Result<void>::success();
}

Result<void> LibcService::rand(ApiInvocation& invocation) {
    random_state_ = random_state_ * 1103515245u + 12345u;
    invocation.set_result_u32((random_state_ >> 16u) & 0x7fffu);
    return Result<void>::success();
}

Result<void> LibcService::snprintf(ApiInvocation& invocation) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto capacity = required_arg(invocation, 1);
    if(!capacity) return Result<void>::failure(capacity.error());
    auto format = required_arg(invocation, 2);
    if(!format) return Result<void>::failure(format.error());

    auto formatted = format_guest_printf(invocation, GuestPtr{format.value()}, 3);
    if(!formatted) return Result<void>::failure(formatted.error());
    if(capacity.value() != 0) {
        auto written = write_guest_cstring(
            invocation.memory(),
            GuestPtr{dest.value()},
            formatted.value(),
            capacity.value());
        if(!written) return written;
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(formatted.value().size()));
    return Result<void>::success();
}

} // namespace narval
