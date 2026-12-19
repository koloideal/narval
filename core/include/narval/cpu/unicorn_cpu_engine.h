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

    Result<void> restore(const CpuContext& context, const CpuContext* baseline = nullptr) override;
    Result<CpuContext> capture() const override;
    Result<RunOutcome> run_slice(RunBudget budget) override;
    void set_fast_thunk_handler(FastThunkHandler handler) override;
    Result<void> set_api_thunk_region(GuestPtr base, std::size_t size) override;
    Result<void> map_mmio(GuestPtr base, std::size_t size, MmioDevice& device) override;

private:
    UnicornCpuEngine();

    static void code_hook(uc_struct* uc, std::uint64_t address, std::uint32_t size, void* user_data);
    static bool mem_invalid_hook(
        uc_struct* uc,
        int type,
        std::uint64_t address,
        int size,
        std::int64_t value,
        void* user_data);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace narval
