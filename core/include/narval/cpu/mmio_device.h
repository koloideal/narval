#pragma once

#include <cstdint>

namespace narval {

// Guest-visible memory-mapped device. Guest accesses inside a mapped MMIO
// window are delivered as (offset, size) callbacks; offset is relative to the
// window base and size is 1/2/4.
class MmioDevice {
public:
    virtual ~MmioDevice() = default;

    virtual std::uint64_t mmio_read(std::uint64_t offset, unsigned size) = 0;
    virtual void mmio_write(std::uint64_t offset, unsigned size, std::uint64_t value) = 0;
};

} // namespace narval
