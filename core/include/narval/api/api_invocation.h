#pragma once

#include <cstdint>
#include <narval/api/api_import_layout.h>
#include <narval/cpu/cpu_context.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>
#include <narval/runtime/execution_context.h>
#include <optional>

namespace narval {

class ApiInvocation {
public:
    ApiInvocation(
        const ApiImportPlacement& placement,
        CpuContext& cpu,
        GuestMemory& memory);

    const ApiImportPlacement& placement() const;
    CpuContext& cpu();
    const CpuContext& cpu() const;
    GuestMemory& memory();

    Result<std::uint32_t> arg32(std::size_t index) const;
    void set_result_u32(std::uint32_t value);
    void set_result_u64(std::uint64_t value);
    void complete_return();

    void request_block(WaitDescriptor wait, std::uint32_t result_when_woken);
    bool block_requested() const;
    const std::optional<WaitDescriptor>& wait() const;
    std::uint32_t result_when_woken() const;

private:
    const ApiImportPlacement* placement_;
    CpuContext* cpu_;
    GuestMemory* memory_;
    std::optional<WaitDescriptor> wait_;
    std::uint32_t result_when_woken_ = 0;
};

} // namespace narval
