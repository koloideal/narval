#pragma once

#include <narval/memory/guest_memory.h>

namespace narval {

class SegmentedGuestMemory final : public GuestMemory {
public:
    Result<void> map(
        GuestPtr base,
        std::size_t size,
        MemoryPermission permissions,
        std::string name) override;
    Result<void> unmap(GuestPtr base, std::size_t size) override;
    Result<void> protect(GuestPtr base, std::size_t size, MemoryPermission permissions) override;
    Result<void> write(GuestPtr address, std::span<const std::byte> bytes) override;
    Result<std::vector<std::byte>> read(GuestPtr address, std::size_t size) const override;
    Result<void> write_u32(GuestPtr address, std::uint32_t value) override;
    Result<std::uint32_t> read_u32(GuestPtr address) const override;
    bool is_mapped(GuestPtr address) const override;
    std::vector<MemoryRegion> regions() const override;

private:
    struct Segment {
        GuestPtr base;
        std::vector<std::byte> bytes;
        MemoryPermission permissions;
        std::string name;

        std::uint64_t end() const {
            return static_cast<std::uint64_t>(base.value) + bytes.size();
        }

        bool contains(std::uint32_t address) const {
            return address >= base.value && static_cast<std::uint64_t>(address) < end();
        }
    };

    Segment* find_segment(std::uint32_t address);
    const Segment* find_segment(std::uint32_t address) const;

    std::vector<Segment> segments_;
};

} // namespace narval
