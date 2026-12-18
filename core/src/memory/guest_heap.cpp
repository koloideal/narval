#include <narval/memory/guest_heap.h>

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace narval {
namespace {

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

Error heap_error(ErrorCode code, std::string message) {
    return Error::make(code, "guest heap: " + std::move(message));
}

} // namespace

Result<GuestHeap> GuestHeap::create(
    GuestMemory& memory,
    GuestPtr base,
    std::size_t size,
    std::string name) {
    auto mapped = memory.map(base, size, MemoryPermission::Read | MemoryPermission::Write, std::move(name));
    if(!mapped) {
        return Result<GuestHeap>::failure(mapped.error());
    }
    return Result<GuestHeap>::success(GuestHeap(memory, base, size));
}

GuestHeap::GuestHeap(GuestMemory& memory, GuestPtr base, std::size_t size)
    : memory_(memory), base_(base), size_(size) {
    blocks_.push_back(Block{0, size, true});
}

Result<GuestPtr> GuestHeap::allocate(std::size_t size, std::size_t alignment) {
    if(size == 0) size = 1;
    if(alignment == 0 || (alignment & (alignment - 1u)) != 0) {
        return Result<GuestPtr>::failure(heap_error(ErrorCode::InvalidArgument, "alignment is not a power of two"));
    }

    for(auto it = blocks_.begin(); it != blocks_.end(); ++it) {
        if(!it->free) continue;
        const std::uint64_t block_start = static_cast<std::uint64_t>(base_.value) + it->offset;
        const std::uint64_t aligned_start = align_up(block_start, alignment);
        const std::uint64_t padding = aligned_start - block_start;
        if(padding + size > it->size) continue;

        const std::uint32_t allocation_offset = static_cast<std::uint32_t>(aligned_start - base_.value);
        if(padding != 0) {
            const std::size_t remaining_size = it->size - static_cast<std::size_t>(padding);
            it->size = static_cast<std::size_t>(padding);
            it = blocks_.insert(std::next(it), Block{static_cast<std::uint32_t>(it->offset + padding), remaining_size, true});
        }

        if(size == it->size) {
            it->free = false;
        } else {
            const auto remaining_offset = static_cast<std::uint32_t>(allocation_offset + size);
            const std::size_t remaining_size = it->size - size;
            it->size = size;
            it->free = false;
            blocks_.insert(std::next(it), Block{remaining_offset, remaining_size, true});
        }
        // Zero-fill every allocation, not just fresh pages (invariant 4.1.12 —
        // measured decision: zeroed heap is empirically closer to hardware than
        // any uniform garbage). Fresh unicorn pages are already zero, but a
        // recycled free-list block carries stale guest bytes — and apps do read
        // uninitialized malloc memory on hardware, where pointer-shaped slots
        // happen to be zero or valid stale pointers. blackjack evidence: a
        // recycled node slot held ASCII of a previously freed string and the
        // app jumped into it as a callback pointer.
        const std::vector<std::byte> zeros(size, std::byte{0});
        auto zeroed = memory_.write(GuestPtr{static_cast<std::uint32_t>(aligned_start)}, zeros);
        if(!zeroed) {
            return Result<GuestPtr>::failure(zeroed.error());
        }
        return Result<GuestPtr>::success(GuestPtr{static_cast<std::uint32_t>(aligned_start)});
    }

    return Result<GuestPtr>::failure(heap_error(ErrorCode::OutOfBounds, "allocation failed: out of guest heap memory"));
}

Result<GuestPtr> GuestHeap::allocate_zeroed(std::size_t count, std::size_t size) {
    if(size != 0 && count > (std::numeric_limits<std::size_t>::max() / size)) {
        return Result<GuestPtr>::failure(heap_error(ErrorCode::InvalidArgument, "zeroed allocation size overflows"));
    }
    const std::size_t total = count * size;
    return allocate(total, 8);
}

Result<void> GuestHeap::free(GuestPtr address) {
    if(address.value == 0) return Result<void>::success();
    auto it = find_allocation(address);
    if(it == blocks_.end()) {
        // Tolerate interior/unknown frees: firmware memmgr would corrupt, but
        // crashing the whole guest app on a sloppy free is worse than a leak.
        // The scan covers free blocks too: coalescing absorbs a freed block's
        // start into its neighbor, so a double-free otherwise resurfaces as
        // "unknown pointer" after the merge.
        // Inclusive start: find_allocation only matches live blocks, so an
        // exact-start hit here is always a free block — the canonical
        // double-free shape.
        for(const auto& block : blocks_) {
            const std::uint32_t start = base_.value + block.offset;
            if(address.value >= start && address.value < start + block.size) {
                return Result<void>::success();
            }
        }
        char detail[96];
        std::snprintf(detail, sizeof(detail), "free of unknown or interior guest pointer 0x%08x", address.value);
        return Result<void>::failure(heap_error(ErrorCode::InvalidArgument, detail));
    }
    if(it->free) {
        // Double free: vPortFree corrupts the free list silently on hardware
        // and the app typically exits before the corruption matters, so the
        // faithful emulation is a tolerated no-op, not a hard fault.
        return Result<void>::success();
    }
    it->free = true;
    coalesce();
    return Result<void>::success();
}

Result<GuestPtr> GuestHeap::reallocate(GuestPtr address, std::size_t new_size) {
    if(address.value == 0) return allocate(new_size, 8);
    if(new_size == 0) {
        auto freed = free(address);
        if(!freed) return Result<GuestPtr>::failure(freed.error());
        return Result<GuestPtr>::success(GuestPtr{0});
    }

    auto it = find_allocation(address);
    if(it == blocks_.end() || it->free) {
        return Result<GuestPtr>::failure(heap_error(ErrorCode::InvalidArgument, "realloc of invalid guest pointer"));
    }
    const std::size_t old_size = it->size;
    auto replacement = allocate(new_size, 8);
    if(!replacement) return replacement;

    auto old_bytes = memory_.read(address, std::min(old_size, new_size));
    if(!old_bytes) {
        (void)free(replacement.value());
        return Result<GuestPtr>::failure(old_bytes.error());
    }
    auto written = memory_.write(replacement.value(), old_bytes.value());
    if(!written) {
        (void)free(replacement.value());
        return Result<GuestPtr>::failure(written.error());
    }
    auto freed = free(address);
    if(!freed) {
        (void)free(replacement.value());
        return Result<GuestPtr>::failure(freed.error());
    }
    return replacement;
}

GuestPtr GuestHeap::base() const {
    return base_;
}

std::size_t GuestHeap::size() const {
    return size_;
}

std::size_t GuestHeap::allocated_bytes() const {
    std::size_t total = 0;
    for(const auto& block : blocks_) {
        if(!block.free) total += block.size;
    }
    return total;
}

GuestMemory& GuestHeap::memory() {
    return memory_;
}

std::vector<GuestHeap::Block>::iterator GuestHeap::find_allocation(GuestPtr address) {
    if(address.value < base_.value) return blocks_.end();
    const std::uint32_t offset = address.value - base_.value;
    return std::find_if(blocks_.begin(), blocks_.end(), [&](const Block& block) {
        return !block.free && block.offset == offset;
    });
}

void GuestHeap::coalesce() {
    for(std::size_t i = 0; i + 1 < blocks_.size();) {
        if(blocks_[i].free && blocks_[i + 1].free) {
            blocks_[i].size += blocks_[i + 1].size;
            blocks_.erase(blocks_.begin() + static_cast<std::ptrdiff_t>(i + 1));
        } else {
            ++i;
        }
    }
}

} // namespace narval
