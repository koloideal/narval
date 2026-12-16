#include <narval/services/libc_service.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <narval/memory/guest_string.h>
#include <narval/services/guest_printf.h>
#include <sstream>
#include <vector>

namespace narval {
namespace {

Result<std::uint32_t> required_arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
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
        {"strcasecmp", &LibcService::strcasecmp},
        {"strncmp", &LibcService::strncmp},
        {"strcpy", &LibcService::strcpy},
        {"strlcpy", &LibcService::strlcpy},
        {"__errno", &LibcService::errno_ptr},
        {"strtol", &LibcService::strtol_impl},
        {"strtoul", &LibcService::strtol_impl},
        {"strtoll", &LibcService::strtoll_impl},
        {"strtoull", &LibcService::strtoll_impl},
        {"sscanf", &LibcService::sscanf_impl},
        {"__wrap_vsnprintf", &LibcService::vsnprintf},
        {"vsnprintf", &LibcService::vsnprintf},
        {"abort", &LibcService::abort_impl},
        {"strlcat", &LibcService::strlcat},
        {"strncpy", &LibcService::strncpy},
        {"strcat", &LibcService::strcat},
        {"strchr", &LibcService::strchr},
        {"strcspn", &LibcService::strcspn},
        {"strspn", &LibcService::strcspn},
        {"itoa", &LibcService::itoa},
        {"strrchr", &LibcService::strrchr},
        {"strstr", &LibcService::strstr},
        {"strdup", &LibcService::strdup},
        {"atoi", &LibcService::atoi},
        {"abs", &LibcService::abs},
        {"rand", &LibcService::rand},
        {"random", &LibcService::rand},
        {"srand", &LibcService::srand_impl},
        {"snprintf", &LibcService::snprintf},
        {"__wrap_snprintf", &LibcService::snprintf},
        {"__wrap_printf", &LibcService::printf_impl},
        {"printf", &LibcService::printf_impl},
        {"__wrap_puts", &LibcService::puts_impl},
        {"puts", &LibcService::puts_impl},
        {"__wrap_putchar", &LibcService::putchar_impl},
        {"putchar", &LibcService::putchar_impl},
        {"__wrap_putc", &LibcService::putchar_impl},
        {"__wrap_getchar", &LibcService::getchar_impl},
        {"__wrap_getc", &LibcService::getchar_impl},
        {"__wrap_fflush", &LibcService::fflush_impl},
        {"__wrap_strtof", &LibcService::strtof_impl},
        {"strtof", &LibcService::strtof_impl},
        {"__wrap_strtod", &LibcService::strtod_impl},
        {"strtod", &LibcService::strtod_impl},
        {"atof", &LibcService::strtod_impl},
        {"__aeabi_uldivmod", &LibcService::aeabi_uldivmod},
        {"__aeabi_ldivmod", &LibcService::aeabi_ldivmod},
        {"__aeabi_uidivmod", &LibcService::aeabi_uidivmod},
        {"__aeabi_idivmod", &LibcService::aeabi_idivmod},
        {"__aeabi_i2d", &LibcService::aeabi_i2d},
        {"__aeabi_ui2d", &LibcService::aeabi_ui2d},
        {"__aeabi_l2d", &LibcService::aeabi_l2d},
        {"__aeabi_ul2d", &LibcService::aeabi_ul2d},
        {"__aeabi_f2d", &LibcService::aeabi_f2d},
        {"__aeabi_d2iz", &LibcService::aeabi_d2iz},
        {"__aeabi_d2uiz", &LibcService::aeabi_d2uiz},
        {"__aeabi_d2f", &LibcService::aeabi_d2f},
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
    if(allocated && size.value() != 0) {
        // Firmware heap memory is recycled SRAM: malloc hands the application
        // bytes left over from previous allocations, never zeros. Applications
        // that skip initialization observe nonzero garbage on hardware, and a
        // pristine heap silently changes their behavior — gameoflife keys its
        // initial field seeding off an uninitialized malloc byte and never
        // seeds at all against a zeroed heap. The fill is deterministic
        // (0xAA) rather than random so corpus scans stay reproducible.
        // calloc still zeroes explicitly, and internal runtime allocations
        // bypass this fill entirely.
        std::vector<std::byte> garbage(size.value(), std::byte{0xaa});
        (void)invocation.memory().write(allocated.value(), garbage);
    }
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

Result<void> LibcService::strcspn(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto reject_ptr = required_arg(invocation, 1);
    if(!reject_ptr) return Result<void>::failure(reject_ptr.error());
    auto str = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!str) return Result<void>::failure(str.error());
    auto reject = read_guest_cstring(invocation.memory(), GuestPtr{reject_ptr.value()});
    if(!reject) return Result<void>::failure(reject.error());
    const bool span = std::string(invocation.placement().name) == "strspn";
    std::size_t count = 0;
    for(char c : str.value()) {
        const bool in_set = reject.value().find(c) != std::string::npos;
        if(in_set == !span) break;
        ++count;
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(count));
    return Result<void>::success();
}

Result<void> LibcService::itoa(ApiInvocation& invocation) {
    auto value = required_arg(invocation, 0);
    auto buffer = required_arg(invocation, 1);
    auto base = required_arg(invocation, 2);
    if(!value || !buffer || !base) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "itoa args"));
    }
    const int v = static_cast<std::int32_t>(value.value());
    const unsigned b = base.value() ? base.value() : 10;
    std::string digits;
    if(b == 10 && v < 0) {
        digits = "-" + std::to_string(-static_cast<std::int64_t>(v));
    } else if(b == 16) {
        char tmp[16];
        ::snprintf(tmp, sizeof(tmp), "%x", static_cast<unsigned>(v));
        digits = tmp;
    } else {
        digits = std::to_string(static_cast<unsigned>(v));
    }
    std::vector<std::byte> raw(digits.size() + 1);
    for(std::size_t i = 0; i < digits.size(); ++i) raw[i] = static_cast<std::byte>(digits[i]);
    raw.back() = std::byte{0};
    (void)invocation.memory().write(GuestPtr{buffer.value()}, raw);
    invocation.set_result_u32(buffer.value());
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

Result<void> LibcService::srand_impl(ApiInvocation& invocation) {
    auto seed = required_arg(invocation, 0);
    if(!seed) return Result<void>::failure(seed.error());
    random_state_ = seed.value() == 0 ? 1u : seed.value();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LibcService::printf_impl(ApiInvocation& invocation) {
    auto format = required_arg(invocation, 0);
    if(!format) return Result<void>::failure(format.error());
    auto formatted = format_guest_printf(invocation, GuestPtr{format.value()}, 1);
    if(!formatted) return Result<void>::failure(formatted.error());
    std::fputs(formatted.value().c_str(), stdout);
    invocation.set_result_u32(static_cast<std::uint32_t>(formatted.value().size()));
    return Result<void>::success();
}

Result<void> LibcService::puts_impl(ApiInvocation& invocation) {
    auto str = read_string_arg(invocation, 0);
    if(!str) return Result<void>::failure(str.error());
    std::fputs(str.value().c_str(), stdout);
    std::fputc('\n', stdout);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LibcService::putchar_impl(ApiInvocation& invocation) {
    auto chr = required_arg(invocation, 0);
    if(!chr) return Result<void>::failure(chr.error());
    std::fputc(static_cast<int>(chr.value() & 0xffu), stdout);
    invocation.set_result_u32(chr.value());
    return Result<void>::success();
}

Result<void> LibcService::getchar_impl(ApiInvocation& invocation) {
    // No stdin in the emulator: report EOF.
    invocation.set_result_u32(0xffffffffu);
    return Result<void>::success();
}

Result<void> LibcService::fflush_impl(ApiInvocation& invocation) {
    std::fflush(stdout);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> LibcService::strtof_impl(ApiInvocation& invocation) {
    auto str = read_string_arg(invocation, 0);
    if(!str) return Result<void>::failure(str.error());
    char* end = nullptr;
    const float value = std::strtof(str.value().c_str(), &end);
    auto endptr = required_arg(invocation, 1);
    if(endptr && endptr.value() != 0) {
        const std::uint32_t start = required_arg(invocation, 0).value();
        const std::uint32_t end_addr = start + static_cast<std::uint32_t>(end - str.value().c_str());
        (void)invocation.memory().write_u32(GuestPtr{endptr.value()}, end_addr);
    }
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    invocation.set_result_u32(bits);
    return Result<void>::success();
}

Result<void> LibcService::strtod_impl(ApiInvocation& invocation) {
    auto str = read_string_arg(invocation, 0);
    if(!str) return Result<void>::failure(str.error());
    char* end = nullptr;
    const double value = std::strtod(str.value().c_str(), &end);
    auto endptr = required_arg(invocation, 1);
    if(endptr && endptr.value() != 0) {
        const std::uint32_t start = required_arg(invocation, 0).value();
        const std::uint32_t end_addr = start + static_cast<std::uint32_t>(end - str.value().c_str());
        (void)invocation.memory().write_u32(GuestPtr{endptr.value()}, end_addr);
    }
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, 8);
    invocation.set_result_u64(bits);
    return Result<void>::success();
}

Result<void> LibcService::aeabi_uldivmod(ApiInvocation& invocation) {
    const std::uint64_t numerator =
        (static_cast<std::uint64_t>(invocation.cpu().r[1]) << 32u) | invocation.cpu().r[0];
    const std::uint64_t denominator =
        (static_cast<std::uint64_t>(invocation.cpu().r[3]) << 32u) | invocation.cpu().r[2];
    const std::uint64_t quotient = denominator == 0 ? 0 : numerator / denominator;
    const std::uint64_t remainder = denominator == 0 ? 0 : numerator % denominator;
    invocation.cpu().r[0] = static_cast<std::uint32_t>(quotient & 0xffffffffu);
    invocation.cpu().r[1] = static_cast<std::uint32_t>(quotient >> 32u);
    invocation.cpu().r[2] = static_cast<std::uint32_t>(remainder & 0xffffffffu);
    invocation.cpu().r[3] = static_cast<std::uint32_t>(remainder >> 32u);
    return Result<void>::success();
}

Result<void> LibcService::aeabi_ldivmod(ApiInvocation& invocation) {
    const std::int64_t numerator = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(invocation.cpu().r[1]) << 32u) | invocation.cpu().r[0]);
    const std::int64_t denominator = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(invocation.cpu().r[3]) << 32u) | invocation.cpu().r[2]);
    const std::int64_t quotient = denominator == 0 ? 0 : numerator / denominator;
    const std::int64_t remainder = denominator == 0 ? 0 : numerator % denominator;
    invocation.cpu().r[0] = static_cast<std::uint32_t>(quotient & 0xffffffffu);
    invocation.cpu().r[1] = static_cast<std::uint32_t>((quotient >> 32u) & 0xffffffffu);
    invocation.cpu().r[2] = static_cast<std::uint32_t>(remainder & 0xffffffffu);
    invocation.cpu().r[3] = static_cast<std::uint32_t>((remainder >> 32u) & 0xffffffffu);
    return Result<void>::success();
}

Result<void> LibcService::aeabi_uidivmod(ApiInvocation& invocation) {
    const std::uint32_t numerator = invocation.cpu().r[0];
    const std::uint32_t denominator = invocation.cpu().r[1];
    invocation.cpu().r[0] = denominator == 0 ? 0 : numerator / denominator;
    invocation.cpu().r[1] = denominator == 0 ? 0 : numerator % denominator;
    return Result<void>::success();
}

Result<void> LibcService::aeabi_idivmod(ApiInvocation& invocation) {
    const std::int32_t numerator = static_cast<std::int32_t>(invocation.cpu().r[0]);
    const std::int32_t denominator = static_cast<std::int32_t>(invocation.cpu().r[1]);
    invocation.cpu().r[0] = denominator == 0 ? 0 : static_cast<std::uint32_t>(numerator / denominator);
    invocation.cpu().r[1] = denominator == 0 ? 0 : static_cast<std::uint32_t>(numerator % denominator);
    return Result<void>::success();
}

namespace {

void set_double_result(ApiInvocation& invocation, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, 8);
    invocation.set_result_u64(bits);
}

double read_double_arg(ApiInvocation& invocation) {
    const std::uint64_t bits =
        (static_cast<std::uint64_t>(invocation.cpu().r[1]) << 32u) | invocation.cpu().r[0];
    double value = 0;
    std::memcpy(&value, &bits, 8);
    return value;
}

} // namespace

Result<void> LibcService::aeabi_i2d(ApiInvocation& invocation) {
    set_double_result(invocation, static_cast<double>(static_cast<std::int32_t>(invocation.cpu().r[0])));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_ui2d(ApiInvocation& invocation) {
    set_double_result(invocation, static_cast<double>(invocation.cpu().r[0]));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_l2d(ApiInvocation& invocation) {
    const std::int64_t value = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(invocation.cpu().r[1]) << 32u) | invocation.cpu().r[0]);
    set_double_result(invocation, static_cast<double>(value));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_ul2d(ApiInvocation& invocation) {
    const std::uint64_t value =
        (static_cast<std::uint64_t>(invocation.cpu().r[1]) << 32u) | invocation.cpu().r[0];
    set_double_result(invocation, static_cast<double>(value));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_f2d(ApiInvocation& invocation) {
    float value = 0;
    std::memcpy(&value, &invocation.cpu().r[0], 4);
    set_double_result(invocation, static_cast<double>(value));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_d2iz(ApiInvocation& invocation) {
    invocation.set_result_u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(read_double_arg(invocation))));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_d2uiz(ApiInvocation& invocation) {
    invocation.set_result_u32(static_cast<std::uint32_t>(read_double_arg(invocation)));
    return Result<void>::success();
}

Result<void> LibcService::aeabi_d2f(ApiInvocation& invocation) {
    const float value = static_cast<float>(read_double_arg(invocation));
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    invocation.set_result_u32(bits);
    return Result<void>::success();
}

Result<void> LibcService::snprintf(ApiInvocation& invocation) {
    return snprintf_common(invocation, false);
}

Result<void> LibcService::vsnprintf(ApiInvocation& invocation) {
    return snprintf_common(invocation, true);
}

Result<void> LibcService::snprintf_common(ApiInvocation& invocation, bool va_list_form) {
    auto dest = required_arg(invocation, 0);
    if(!dest) return Result<void>::failure(dest.error());
    auto capacity = required_arg(invocation, 1);
    if(!capacity) return Result<void>::failure(capacity.error());
    auto format = required_arg(invocation, 2);
    if(!format) return Result<void>::failure(format.error());

    auto formatted = va_list_form
        ? format_guest_vprintf(invocation, GuestPtr{format.value()}, GuestPtr{required_arg(invocation, 3).value()})
        : format_guest_printf(invocation, GuestPtr{format.value()}, 3);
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


Result<void> LibcService::strlcpy(ApiInvocation& invocation) {
    auto dst = required_arg(invocation, 0);
    if(!dst) return Result<void>::failure(dst.error());
    auto src = required_arg(invocation, 1);
    if(!src) return Result<void>::failure(src.error());
    auto size = required_arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    auto source = read_guest_cstring(invocation.memory(), GuestPtr{src.value()});
    if(!source) return Result<void>::failure(source.error());
    const std::size_t length = source.value().size();
    if(size.value() != 0) {
        const std::size_t copy_count = std::min<std::size_t>(length, size.value() - 1);
        std::vector<std::byte> bytes(copy_count + 1, std::byte{0});
        for(std::size_t i = 0; i < copy_count; ++i) bytes[i] = static_cast<std::byte>(source.value()[i]);
        auto written = invocation.memory().write(GuestPtr{dst.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(length));
    return Result<void>::success();
}

Result<void> LibcService::strlcat(ApiInvocation& invocation) {
    auto dst = required_arg(invocation, 0);
    if(!dst) return Result<void>::failure(dst.error());
    auto src = required_arg(invocation, 1);
    if(!src) return Result<void>::failure(src.error());
    auto size = required_arg(invocation, 2);
    if(!size) return Result<void>::failure(size.error());
    auto current = read_guest_cstring(invocation.memory(), GuestPtr{dst.value()});
    if(!current) return Result<void>::failure(current.error());
    auto source = read_guest_cstring(invocation.memory(), GuestPtr{src.value()});
    if(!source) return Result<void>::failure(source.error());
    const std::size_t current_length = std::min<std::size_t>(current.value().size(), size.value());
    const std::size_t total = current_length + source.value().size();
    if(current_length < size.value()) {
        const std::size_t space = size.value() - current_length - 1;
        const std::size_t copy_count = std::min<std::size_t>(space, source.value().size());
        std::vector<std::byte> bytes(copy_count + 1, std::byte{0});
        for(std::size_t i = 0; i < copy_count; ++i) bytes[i] = static_cast<std::byte>(source.value()[i]);
        auto written = invocation.memory().write(GuestPtr{dst.value() + static_cast<std::uint32_t>(current.value().size())},
            std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(total));
    return Result<void>::success();
}


Result<void> LibcService::errno_ptr(ApiInvocation& invocation) {
    if(errno_cell_ == 0) {
        auto allocation = heap_->allocate(4, 4);
        if(!allocation) return Result<void>::failure(allocation.error());
        errno_cell_ = allocation.value().value;
    }
    invocation.set_result_u32(errno_cell_);
    return Result<void>::success();
}

Result<void> LibcService::abort_impl(ApiInvocation& invocation) {
    // Guest abort terminates the current slice with a failure visible to the
    // host; there is no correct value to return.
    return Result<void>::failure(Error::make(ErrorCode::Unsupported, "guest called abort()"));
}


Result<void> LibcService::strtol_impl(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto endptr = required_arg(invocation, 1);
    if(!endptr) return Result<void>::failure(endptr.error());
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    auto base = required_arg(invocation, 2);
    const int base_value = base ? static_cast<int>(base.value()) : 10;
    char* end = nullptr;
    const long value = std::strtol(text.value().c_str(), &end, base_value);
    if(endptr.value() != 0 && end != nullptr) {
        const std::uint32_t guest_end =
            ptr.value() + static_cast<std::uint32_t>(end - text.value().c_str());
        auto written = invocation.memory().write_u32(GuestPtr{endptr.value()}, guest_end);
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(static_cast<std::uint32_t>(value));
    return Result<void>::success();
}

Result<void> LibcService::strtoll_impl(ApiInvocation& invocation) {
    auto ptr = required_arg(invocation, 0);
    if(!ptr) return Result<void>::failure(ptr.error());
    auto endptr = required_arg(invocation, 1);
    if(!endptr) return Result<void>::failure(endptr.error());
    auto text = read_guest_cstring(invocation.memory(), GuestPtr{ptr.value()});
    if(!text) return Result<void>::failure(text.error());
    auto base = required_arg(invocation, 2);
    const int base_value = base ? static_cast<int>(base.value()) : 10;
    char* end = nullptr;
    const bool signless = std::string(invocation.placement().name) == "strtoull";
    const unsigned long long value = signless
        ? std::strtoull(text.value().c_str(), &end, base_value)
        : static_cast<unsigned long long>(std::strtoll(text.value().c_str(), &end, base_value));
    if(endptr.value() != 0 && end != nullptr) {
        const std::uint32_t guest_end =
            ptr.value() + static_cast<std::uint32_t>(end - text.value().c_str());
        auto written = invocation.memory().write_u32(GuestPtr{endptr.value()}, guest_end);
        if(!written) return Result<void>::failure(written.error());
    }
    // AAPCS 64-bit integer return: low half in r0, high half in r1.
    invocation.set_result_u32(static_cast<std::uint32_t>(value & 0xffffffffull));
    invocation.cpu().r[1] = static_cast<std::uint32_t>(value >> 32u);
    return Result<void>::success();
}

Result<void> LibcService::sscanf_impl(ApiInvocation& invocation) {
    auto input_ptr = required_arg(invocation, 0);
    auto format_ptr = required_arg(invocation, 1);
    if(!input_ptr || !format_ptr) return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "sscanf args"));
    auto input = read_guest_cstring(invocation.memory(), GuestPtr{input_ptr.value()});
    if(!input) return Result<void>::failure(input.error());
    auto format = read_guest_cstring(invocation.memory(), GuestPtr{format_ptr.value()});
    if(!format) return Result<void>::failure(format.error());

    // Covers the dominant integer/string conversions with guest-memory
    // writeback; width specifiers and exotic conversions are out of scope.
    std::size_t input_pos = 0;
    const std::string& source = input.value();
    std::uint32_t converted = 0;
    std::size_t arg_index = 2;

    auto skip_space = [&]() {
        while(input_pos < source.size() && std::isspace(static_cast<unsigned char>(source[input_pos]))) ++input_pos;
    };

    for(std::size_t f = 0; f < format.value().size(); ++f) {
        if(format.value()[f] != '%') {
            if(input_pos < source.size() && source[input_pos] == format.value()[f]) ++input_pos;
            continue;
        }
        ++f;
        if(f >= format.value().size()) break;
        if(format.value()[f] == '%') {
            if(input_pos < source.size() && source[input_pos] == '%') ++input_pos;
            continue;
        }
        const char conv = format.value()[f];
        auto dest = required_arg(invocation, arg_index++);
        if(!dest) break;

        auto write_u32 = [&](std::uint32_t value) {
            std::byte raw[4] = {
                static_cast<std::byte>(value & 0xff),
                static_cast<std::byte>((value >> 8) & 0xff),
                static_cast<std::byte>((value >> 16) & 0xff),
                static_cast<std::byte>((value >> 24) & 0xff)};
            (void)invocation.memory().write(GuestPtr{dest.value()}, std::span<const std::byte>(raw, 4));
        };

        if(conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x') {
            skip_space();
            const int base = conv == 'x' ? 16 : 10;
            char* end = nullptr;
            const long value = std::strtol(source.c_str() + input_pos, &end, base);
            if(end == source.c_str() + input_pos) break;
            input_pos += static_cast<std::size_t>(end - (source.c_str() + input_pos));
            write_u32(static_cast<std::uint32_t>(value));
            ++converted;
        } else if(conv == 's') {
            skip_space();
            std::size_t end = input_pos;
            while(end < source.size() && !std::isspace(static_cast<unsigned char>(source[end]))) ++end;
            const std::size_t length = end - input_pos;
            if(length == 0) break;
            std::vector<std::byte> bytes(length + 1, std::byte{0});
            for(std::size_t i = 0; i < length; ++i) bytes[i] = static_cast<std::byte>(source[input_pos + i]);
            (void)invocation.memory().write(GuestPtr{dest.value()}, std::span<const std::byte>(bytes.data(), bytes.size()));
            input_pos = end;
            ++converted;
        } else if(conv == 'c') {
            if(input_pos >= source.size()) break;
            std::byte raw[1] = {static_cast<std::byte>(source[input_pos])};
            (void)invocation.memory().write(GuestPtr{dest.value()}, std::span<const std::byte>(raw, 1));
            ++input_pos;
            ++converted;
        } else {
            break;
        }
    }
    invocation.set_result_u32(converted);
    return Result<void>::success();
}

Result<void> LibcService::strcasecmp(ApiInvocation& invocation) {
    auto lhs = read_string_arg(invocation, 0);
    if(!lhs) return Result<void>::failure(lhs.error());
    auto rhs = read_string_arg(invocation, 1);
    if(!rhs) return Result<void>::failure(rhs.error());
    const auto lower = [](std::string text) {
        for(char& c : text) {
            if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return text;
    };
    const int cmp = lower(lhs.value()).compare(lower(rhs.value()));
    invocation.set_result_u32(static_cast<std::uint32_t>(cmp < 0 ? -1 : cmp > 0 ? 1 : 0));
    return Result<void>::success();
}

} // namespace narval
