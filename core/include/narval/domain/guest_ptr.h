#pragma once

#include <compare>
#include <cstdint>

namespace narval {

struct GuestPtr {
    std::uint32_t value = 0;

    constexpr GuestPtr() = default;
    explicit constexpr GuestPtr(std::uint32_t address) : value(address) {}

    static constexpr GuestPtr null() {
        return GuestPtr{0};
    }

    constexpr bool is_null() const {
        return value == 0;
    }

    constexpr auto operator<=>(const GuestPtr&) const = default;
};

constexpr GuestPtr operator+(GuestPtr ptr, std::uint32_t offset) {
    return GuestPtr{ptr.value + offset};
}

constexpr GuestPtr operator-(GuestPtr ptr, std::uint32_t offset) {
    return GuestPtr{ptr.value - offset};
}

constexpr std::uint32_t operator-(GuestPtr lhs, GuestPtr rhs) {
    return lhs.value - rhs.value;
}

} // namespace narval
