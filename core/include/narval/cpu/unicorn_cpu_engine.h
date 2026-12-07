#pragma once

#include <memory>
#include <narval/cpu/cpu_engine.h>
#include <narval/memory/guest_memory.h>

struct uc_struct;

namespace narval {

class UnicornCpuEngine final : public CpuEngine {
public:
    static Result<std::unique_ptr<UnicornCpuEngine>> create();
    ~UnicornCpuEngine() override;

    UnicornCpuEngine(const UnicornCpuEngine&) = delete;
    UnicornCpuEngine& operator=(const UnicornCpuEngine&) = delete;

    GuestMemory& memory();

    Result<void> restore(const CpuContext& context) override;
    Result<CpuContext> capture() const override;
    Result<RunOutcome> run_slice(RunBudget budget) override;
    Result<void> set_api_thunk_region(GuestPtr base, std::size_t size) override;

private:
    UnicornCpuEngine();

    static void code_hook(uc_struct* uc, std::uint64_t address, std::uint32_t size, void* user_data);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace narval
