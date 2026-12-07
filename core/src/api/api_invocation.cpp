#include <narval/api/api_invocation.h>

namespace narval {

ApiInvocation::ApiInvocation(
    const ApiImportPlacement& placement,
    CpuContext& cpu,
    GuestMemory& memory)
    : placement_(&placement), cpu_(&cpu), memory_(&memory) {}

const ApiImportPlacement& ApiInvocation::placement() const {
    return *placement_;
}

CpuContext& ApiInvocation::cpu() {
    return *cpu_;
}

const CpuContext& ApiInvocation::cpu() const {
    return *cpu_;
}

GuestMemory& ApiInvocation::memory() {
    return *memory_;
}

Result<std::uint32_t> ApiInvocation::arg32(std::size_t index) const {
    if(index < cpu_->r.size()) {
        return Result<std::uint32_t>::success(cpu_->r[index]);
    }
    const std::size_t stack_index = index - cpu_->r.size();
    if(stack_index > (0xffffffffu / 4u)) {
        return Result<std::uint32_t>::failure(Error::make(ErrorCode::OutOfBounds, "API argument index overflows guest stack"));
    }
    return memory_->read_u32(GuestPtr{cpu_->sp + static_cast<std::uint32_t>(stack_index * 4u)});
}

void ApiInvocation::set_result_u32(std::uint32_t value) {
    cpu_->r[0] = value;
}

void ApiInvocation::set_result_u64(std::uint64_t value) {
    cpu_->r[0] = static_cast<std::uint32_t>(value & 0xffffffffu);
    cpu_->r[1] = static_cast<std::uint32_t>(value >> 32u);
}

void ApiInvocation::complete_return() {
    cpu_->pc = cpu_->lr;
}

void ApiInvocation::request_block(WaitDescriptor wait, std::uint32_t result_when_woken) {
    wait_ = wait;
    result_when_woken_ = result_when_woken;
}

bool ApiInvocation::block_requested() const {
    return wait_.has_value();
}

const std::optional<WaitDescriptor>& ApiInvocation::wait() const {
    return wait_;
}

std::uint32_t ApiInvocation::result_when_woken() const {
    return result_when_woken_;
}

} // namespace narval
