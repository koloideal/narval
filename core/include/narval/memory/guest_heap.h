#pragma once

#include <cstddef>
#include <cstdint>
#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <narval/memory/guest_memory.h>
#include <vector>

namespace narval {

class GuestHeap {
public:
    static Result<GuestHeap> create(
        GuestMemory& memory,
        GuestPtr base,
        std::size_t size,
        std::string name = "guest-heap");

    Result<GuestPtr> allocate(std::size_t size, std::size_t alignment = 8);
    Result<GuestPtr> allocate_zeroed(std::size_t count, std::size_t size);
    Result<void> free(GuestPtr address);
    Result<GuestPtr> reallocate(GuestPtr address, std::size_t new_size);

    GuestPtr base() const;
    std::size_t size() const;
    std::size_t allocated_bytes() const;
    GuestMemory& memory();

private:
    struct Block {
        std::uint32_t offset = 0;
        std::size_t size = 0;
        bool free = true;
    };

    GuestHeap(GuestMemory& memory, GuestPtr base, std::size_t size);

    std::vector<Block>::iterator find_allocation(GuestPtr address);
    void coalesce();

    GuestMemory& memory_;
    GuestPtr base_;
    std::size_t size_ = 0;
    std::vector<Block> blocks_;
};

} // namespace narval
