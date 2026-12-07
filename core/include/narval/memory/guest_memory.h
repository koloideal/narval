#pragma once

#include <cstddef>
#include <cstdint>
#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <span>
#include <string>
#include <vector>

namespace narval {

enum class MemoryPermission : std::uint8_t {
    None = 0,
    Read = 1u << 0u,
    Write = 1u << 1u,
    Execute = 1u << 2u,
};

constexpr MemoryPermission operator|(MemoryPermission lhs, MemoryPermission rhs) {
    return static_cast<MemoryPermission>(
        static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
}

constexpr MemoryPermission operator&(MemoryPermission lhs, MemoryPermission rhs) {
    return static_cast<MemoryPermission>(
        static_cast<std::uint8_t>(lhs) & static_cast<std::uint8_t>(rhs));
}

constexpr bool has_permission(MemoryPermission value, MemoryPermission required) {
    return (static_cast<std::uint8_t>(value) & static_cast<std::uint8_t>(required)) ==
           static_cast<std::uint8_t>(required);
}

struct MemoryRegion {
    GuestPtr base;
    std::size_t size = 0;
    MemoryPermission permissions = MemoryPermission::None;
    std::string name;
};

class GuestMemory {
public:
    virtual ~GuestMemory() = default;

    virtual Result<void> map(
        GuestPtr base,
        std::size_t size,
        MemoryPermission permissions,
        std::string name) = 0;
    virtual Result<void> unmap(GuestPtr base, std::size_t size) = 0;
    virtual Result<void> protect(GuestPtr base, std::size_t size, MemoryPermission permissions) = 0;
    virtual Result<void> write(GuestPtr address, std::span<const std::byte> bytes) = 0;
    virtual Result<std::vector<std::byte>> read(GuestPtr address, std::size_t size) const = 0;
    virtual Result<void> write_u32(GuestPtr address, std::uint32_t value) = 0;
    virtual Result<std::uint32_t> read_u32(GuestPtr address) const = 0;
    virtual bool is_mapped(GuestPtr address) const = 0;
    virtual std::vector<MemoryRegion> regions() const = 0;
};

} // namespace narval
