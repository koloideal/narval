#include <narval/memory/segmented_guest_memory.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace narval {
namespace {

Error memory_error(ErrorCode code, std::string message) {
    return Error::make(code, std::move(message));
}

bool ranges_overlap(std::uint64_t lhs_base, std::uint64_t lhs_end, std::uint64_t rhs_base, std::uint64_t rhs_end) {
    return lhs_base < rhs_end && rhs_base < lhs_end;
}

} // namespace

Result<void> SegmentedGuestMemory::map(
    GuestPtr base,
    std::size_t size,
    MemoryPermission permissions,
    std::string name) {
    if(size == 0) {
        return Result<void>::failure(memory_error(ErrorCode::InvalidArgument, "cannot map empty memory region"));
    }

    const std::uint64_t end = static_cast<std::uint64_t>(base.value) + size;
    if(end > 0x100000000ull) {
        return Result<void>::failure(memory_error(ErrorCode::OutOfBounds, "memory region crosses guest address space end"));
    }

    for(const auto& segment : segments_) {
        if(ranges_overlap(base.value, end, segment.base.value, segment.end())) {
            return Result<void>::failure(memory_error(
                ErrorCode::MemoryConflict,
                "memory region overlaps existing region '" + segment.name + "'"));
        }
    }

    Segment segment;
    segment.base = base;
    segment.bytes.assign(size, std::byte{0});
    segment.permissions = permissions;
    segment.name = std::move(name);
    segments_.push_back(std::move(segment));
    return Result<void>::success();
}

Result<void> SegmentedGuestMemory::unmap(GuestPtr base, std::size_t size) {
    const auto it = std::find_if(segments_.begin(), segments_.end(), [&](const Segment& segment) {
        return segment.base == base && segment.bytes.size() == size;
    });
    if(it == segments_.end()) {
        return Result<void>::failure(memory_error(
            ErrorCode::NotFound,
            "exact memory region is not mapped; partial unmap is not supported"));
    }
    segments_.erase(it);
    return Result<void>::success();
}

Result<void> SegmentedGuestMemory::protect(
    GuestPtr base,
    std::size_t size,
    MemoryPermission permissions) {
    const auto it = std::find_if(segments_.begin(), segments_.end(), [&](const Segment& segment) {
        return segment.base == base && segment.bytes.size() == size;
    });
    if(it == segments_.end()) {
        return Result<void>::failure(memory_error(
            ErrorCode::NotFound,
            "exact memory region is not mapped; partial protect is not supported"));
    }
    it->permissions = permissions;
    return Result<void>::success();
}

Result<void> SegmentedGuestMemory::write(GuestPtr address, std::span<const std::byte> bytes) {
    std::size_t written = 0;
    while(written < bytes.size()) {
        const std::uint32_t current = address.value + static_cast<std::uint32_t>(written);
        Segment* segment = find_segment(current);
        if(segment == nullptr) {
            return Result<void>::failure(memory_error(
                ErrorCode::OutOfBounds,
                "write to unmapped guest memory at 0x" + std::to_string(current)));
        }
        if(!has_permission(segment->permissions, MemoryPermission::Write)) {
            return Result<void>::failure(memory_error(
                ErrorCode::PermissionDenied,
                "write to non-writable region '" + segment->name + "'"));
        }

        const std::size_t offset = static_cast<std::size_t>(current - segment->base.value);
        const std::size_t available = segment->bytes.size() - offset;
        const std::size_t chunk = std::min(available, bytes.size() - written);
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(written), chunk, segment->bytes.begin() + static_cast<std::ptrdiff_t>(offset));
        written += chunk;
    }
    return Result<void>::success();
}

Result<std::vector<std::byte>> SegmentedGuestMemory::read(GuestPtr address, std::size_t size) const {
    std::vector<std::byte> output;
    output.reserve(size);

    std::size_t read = 0;
    while(read < size) {
        const std::uint32_t current = address.value + static_cast<std::uint32_t>(read);
        const Segment* segment = find_segment(current);
        if(segment == nullptr) {
            return Result<std::vector<std::byte>>::failure(memory_error(
                ErrorCode::OutOfBounds,
                "read from unmapped guest memory at 0x" + std::to_string(current)));
        }
        if(!has_permission(segment->permissions, MemoryPermission::Read)) {
            return Result<std::vector<std::byte>>::failure(memory_error(
                ErrorCode::PermissionDenied,
                "read from non-readable region '" + segment->name + "'"));
        }

        const std::size_t offset = static_cast<std::size_t>(current - segment->base.value);
        const std::size_t available = segment->bytes.size() - offset;
        const std::size_t chunk = std::min(available, size - read);
        output.insert(
            output.end(),
            segment->bytes.begin() + static_cast<std::ptrdiff_t>(offset),
            segment->bytes.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        read += chunk;
    }

    return Result<std::vector<std::byte>>::success(std::move(output));
}

Result<void> SegmentedGuestMemory::write_u32(GuestPtr address, std::uint32_t value) {
    std::array<std::byte, 4> bytes{};
    for(std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::byte>((value >> (i * 8u)) & 0xffu);
    }
    return write(address, bytes);
}

Result<std::uint32_t> SegmentedGuestMemory::read_u32(GuestPtr address) const {
    auto bytes = read(address, 4);
    if(!bytes) {
        return Result<std::uint32_t>::failure(bytes.error());
    }

    std::uint32_t value = 0;
    for(std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(bytes.value()[i]) << (i * 8u);
    }
    return Result<std::uint32_t>::success(value);
}

bool SegmentedGuestMemory::is_mapped(GuestPtr address) const {
    return find_segment(address.value) != nullptr;
}

std::vector<MemoryRegion> SegmentedGuestMemory::regions() const {
    std::vector<MemoryRegion> result;
    result.reserve(segments_.size());
    for(const auto& segment : segments_) {
        result.push_back(MemoryRegion{segment.base, segment.bytes.size(), segment.permissions, segment.name});
    }
    return result;
}

SegmentedGuestMemory::Segment* SegmentedGuestMemory::find_segment(std::uint32_t address) {
    for(auto& segment : segments_) {
        if(segment.contains(address)) return &segment;
    }
    return nullptr;
}

const SegmentedGuestMemory::Segment* SegmentedGuestMemory::find_segment(std::uint32_t address) const {
    for(const auto& segment : segments_) {
        if(segment.contains(address)) return &segment;
    }
    return nullptr;
}

} // namespace narval
