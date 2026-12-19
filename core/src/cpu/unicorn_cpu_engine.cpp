#include <narval/cpu/unicorn_cpu_engine.h>

#include <functional>

#include <algorithm>
#include <array>
#include <cstring>
#include <unicorn/arm.h>
#include <unicorn/unicorn.h>
#include <utility>
#include <vector>

namespace narval {
namespace {

Error unicorn_error(ErrorCode code, const char* operation, uc_err error) {
    return Error::make(
        code,
        std::string(operation) + ": " + uc_strerror(error));
}

Error validation_error(ErrorCode code, std::string message) {
    return Error::make(code, std::move(message));
}

std::uint64_t align_down_page(std::uint64_t value) {
    return value & ~0xfffull;
}

std::uint64_t align_up_page(std::uint64_t value) {
    return (value + 0xfffull) & ~0xfffull;
}

bool ranges_overlap(std::uint64_t lhs_base, std::uint64_t lhs_end, std::uint64_t rhs_base, std::uint64_t rhs_end) {
    return lhs_base < rhs_end && rhs_base < lhs_end;
}

int permission_to_uc(MemoryPermission permissions) {
    int result = 0;
    if(has_permission(permissions, MemoryPermission::Read)) result |= UC_PROT_READ;
    if(has_permission(permissions, MemoryPermission::Write)) result |= UC_PROT_WRITE;
    if(has_permission(permissions, MemoryPermission::Execute)) result |= UC_PROT_EXEC;
    return result;
}

constexpr int general_registers[13] = {
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R4,
    UC_ARM_REG_R5,
    UC_ARM_REG_R6,
    UC_ARM_REG_R7,
    UC_ARM_REG_R8,
    UC_ARM_REG_R9,
    UC_ARM_REG_R10,
    UC_ARM_REG_R11,
    UC_ARM_REG_R12,
};

constexpr int core_register_ids[5] = {
    UC_ARM_REG_SP,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_CPSR,
    UC_ARM_REG_FPSCR,
};

int fp_register(std::size_t index) {
    return UC_ARM_REG_S0 + static_cast<int>(index);
}

// Shared NARVAL_WATCH_ADDR target so host-side GuestMemory::write can report
// stores that bypass Unicorn's execution-time mem hook.
std::uint32_t g_watch_addr = 0;
std::uint32_t g_watch_value = 0;

class UnicornGuestMemory final : public GuestMemory {
public:
    explicit UnicornGuestMemory(uc_engine* uc) : uc_(uc) {}

    Result<void> map(
        GuestPtr base,
        std::size_t size,
        MemoryPermission permissions,
        std::string name) override {
        if(size == 0) {
            return Result<void>::failure(validation_error(ErrorCode::InvalidArgument, "cannot map empty memory region"));
        }
        const std::uint64_t end = static_cast<std::uint64_t>(base.value) + size;
        if(end > 0x100000000ull) {
            return Result<void>::failure(validation_error(ErrorCode::OutOfBounds, "memory region crosses guest address space end"));
        }
        for(const auto& region : regions_) {
            if(ranges_overlap(base.value, end, region.base.value, region.end())) {
                return Result<void>::failure(validation_error(
                    ErrorCode::MemoryConflict,
                    "memory region overlaps existing region '" + region.name + "'"));
            }
        }

        const std::uint64_t aligned_base = align_down_page(base.value);
        const std::uint64_t aligned_end = align_up_page(end);
        const uc_err error = uc_mem_map(
            uc_,
            aligned_base,
            aligned_end - aligned_base,
            permission_to_uc(permissions));
        if(error != UC_ERR_OK) {
            return Result<void>::failure(unicorn_error(ErrorCode::MemoryConflict, "uc_mem_map", error));
        }

        regions_.push_back(RegionRecord{
            base,
            size,
            permissions,
            std::move(name),
            static_cast<std::uint32_t>(aligned_base),
            static_cast<std::size_t>(aligned_end - aligned_base),
        });
        return Result<void>::success();
    }

    Result<void> unmap(GuestPtr base, std::size_t size) override {
        const auto it = find_region_exact(base, size);
        if(it == regions_.end()) {
            return Result<void>::failure(validation_error(
                ErrorCode::NotFound,
                "exact memory region is not mapped; partial unmap is not supported"));
        }

        for(auto other = regions_.begin(); other != regions_.end(); ++other) {
            if(other == it) continue;
            if(ranges_overlap(
                   it->aligned_base,
                   it->aligned_base + it->aligned_size,
                   other->base.value,
                   other->end())) {
                return Result<void>::failure(validation_error(
                    ErrorCode::Unsupported,
                    "cannot unmap a region whose page-aligned range is shared with another region"));
            }
        }

        const uc_err error = uc_mem_unmap(uc_, it->aligned_base, it->aligned_size);
        if(error != UC_ERR_OK) {
            return Result<void>::failure(unicorn_error(ErrorCode::IoFailure, "uc_mem_unmap", error));
        }
        regions_.erase(it);
        return Result<void>::success();
    }

    Result<void> protect(GuestPtr base, std::size_t size, MemoryPermission permissions) override {
        const auto it = find_region_exact(base, size);
        if(it == regions_.end()) {
            return Result<void>::failure(validation_error(
                ErrorCode::NotFound,
                "exact memory region is not mapped; partial protect is not supported"));
        }

        const uc_err error = uc_mem_protect(
            uc_,
            it->aligned_base,
            it->aligned_size,
            permission_to_uc(permissions));
        if(error != UC_ERR_OK) {
            return Result<void>::failure(unicorn_error(ErrorCode::PermissionDenied, "uc_mem_protect", error));
        }
        it->permissions = permissions;
        return Result<void>::success();
    }

    Result<void> write(GuestPtr address, std::span<const std::byte> bytes) override {
        // Host-side writes bypass Unicorn mem hooks; mirror NARVAL_WATCH_ADDR here
        // so host stores to the watched address are also reported.
        if(g_watch_value != 0) {
            for(std::size_t off = 0; off + 4 <= bytes.size(); ++off) {
                std::uint32_t v = 0;
                std::memcpy(&v, bytes.data() + off, 4);
                if(v == g_watch_value) {
                    std::fprintf(stderr,
                        "[watch-host] write 0x%x @0x%08x (+%zu of %u)\n",
                        g_watch_value, static_cast<std::uint32_t>(address.value + off), off,
                        static_cast<unsigned>(bytes.size()));
                    break;
                }
            }
        } else if(g_watch_addr != 0 && bytes.size() != 0 &&
           address.value <= g_watch_addr &&
           g_watch_addr < address.value + static_cast<std::uint32_t>(bytes.size())) {
            const std::size_t off = g_watch_addr - address.value;
            std::uint64_t value = 0;
            const std::size_t avail = std::min<std::size_t>(8, bytes.size() - off);
            std::memcpy(&value, bytes.data() + off, avail);
            std::fprintf(
                stderr,
                "[watch-host] write 0x%llx @0x%08x size=%u\n",
                static_cast<unsigned long long>(value), g_watch_addr,
                static_cast<unsigned>(bytes.size()));
        }
        std::size_t written = 0;
        while(written < bytes.size()) {
            const std::uint32_t current = address.value + static_cast<std::uint32_t>(written);
            RegionRecord* region = find_region_containing(current);
            if(region == nullptr) {
                return Result<void>::failure(validation_error(
                    ErrorCode::OutOfBounds,
                    "write to unmapped guest memory at 0x" + std::to_string(current)));
            }
            if(!has_permission(region->permissions, MemoryPermission::Write)) {
                return Result<void>::failure(validation_error(
                    ErrorCode::PermissionDenied,
                    "write to non-writable region '" + region->name + "'"));
            }

            const std::size_t offset = static_cast<std::size_t>(current - region->aligned_base);
            const std::size_t chunk = std::min(region->aligned_size - offset, bytes.size() - written);
            const uc_err error = uc_mem_write(uc_, current, bytes.data() + written, chunk);
            if(error != UC_ERR_OK) {
                return Result<void>::failure(unicorn_error(ErrorCode::IoFailure, "uc_mem_write", error));
            }
            written += chunk;
        }
        return Result<void>::success();
    }

    Result<std::vector<std::byte>> read(GuestPtr address, std::size_t size) const override {
        std::vector<std::byte> output(size);
        std::size_t read = 0;
        while(read < size) {
            const std::uint32_t current = address.value + static_cast<std::uint32_t>(read);
            const RegionRecord* region = find_region_containing(current);
            if(region == nullptr) {
                return Result<std::vector<std::byte>>::failure(validation_error(
                    ErrorCode::OutOfBounds,
                    "read from unmapped guest memory at 0x" + std::to_string(current)));
            }
            if(!has_permission(region->permissions, MemoryPermission::Read)) {
                return Result<std::vector<std::byte>>::failure(validation_error(
                    ErrorCode::PermissionDenied,
                    "read from non-readable region '" + region->name + "'"));
            }

            const std::size_t offset = static_cast<std::size_t>(current - region->aligned_base);
            const std::size_t chunk = std::min(region->aligned_size - offset, size - read);
            const uc_err error = uc_mem_read(uc_, current, output.data() + read, chunk);
            if(error != UC_ERR_OK) {
                return Result<std::vector<std::byte>>::failure(
                    unicorn_error(ErrorCode::IoFailure, "uc_mem_read", error));
            }
            read += chunk;
        }
        return Result<std::vector<std::byte>>::success(std::move(output));
    }

    Result<void> write_u32(GuestPtr address, std::uint32_t value) override {
        std::array<std::byte, 4> bytes{};
        for(std::size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<std::byte>((value >> (i * 8u)) & 0xffu);
        }
        return write(address, bytes);
    }

    Result<std::uint32_t> read_u32(GuestPtr address) const override {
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

    bool is_mapped(GuestPtr address) const override {
        return find_region_containing(address.value) != nullptr;
    }

    std::vector<MemoryRegion> regions() const override {
        std::vector<MemoryRegion> result;
        result.reserve(regions_.size());
        for(const auto& region : regions_) {
            result.push_back(MemoryRegion{region.base, region.size, region.permissions, region.name});
        }
        return result;
    }

private:
    struct RegionRecord {
        GuestPtr base;
        std::size_t size = 0;
        MemoryPermission permissions = MemoryPermission::None;
        std::string name;
        std::uint32_t aligned_base = 0;
        std::size_t aligned_size = 0;

        std::uint64_t end() const {
            return static_cast<std::uint64_t>(base.value) + size;
        }

        std::uint64_t aligned_end() const {
            return static_cast<std::uint64_t>(aligned_base) + aligned_size;
        }

        bool contains(std::uint32_t address) const {
            return address >= base.value && static_cast<std::uint64_t>(address) < end();
        }

        // Page slack inside the uc_mem_map'd range is guest-visible RAM: guest
        // accesses hit Unicorn's page mapping directly, so host-side reads and
        // writes must accept the same span. Aligned ranges can never overlap
        // (uc_mem_map rejects them), so first-match order is safe.
        bool contains_in_mapped_page(std::uint32_t address) const {
            return address >= aligned_base && static_cast<std::uint64_t>(address) < aligned_end();
        }
    };

    std::vector<RegionRecord>::iterator find_region_exact(GuestPtr base, std::size_t size) {
        return std::find_if(regions_.begin(), regions_.end(), [&](const RegionRecord& region) {
            return region.base == base && region.size == size;
        });
    }

    RegionRecord* find_region_containing(std::uint32_t address) {
        for(auto& region : regions_) {
            if(region.contains_in_mapped_page(address)) return &region;
        }
        return nullptr;
    }

    const RegionRecord* find_region_containing(std::uint32_t address) const {
        for(const auto& region : regions_) {
            if(region.contains_in_mapped_page(address)) return &region;
        }
        return nullptr;
    }

    uc_engine* uc_;
    std::vector<RegionRecord> regions_;
};


} // namespace

struct UnicornCpuEngine::Impl {
    uc_engine* uc = nullptr;
    std::unique_ptr<UnicornGuestMemory> memory;
    uc_hook code_hook_handle = 0;
    std::uint64_t instructions_executed = 0;
    std::uint64_t budget_limit = 0;
    std::uint32_t last_hook_pc = 0;
    bool api_thunk_hit = false;
    std::uint32_t api_thunk_hit_pc = 0;
    bool mem_fault_seen = false;
    std::uint32_t mem_fault_address = 0;
    std::uint32_t mem_fault_size = 0;
    bool mem_fault_write = false;
    uc_hook mem_invalid_hook_handle = 0;
    GuestPtr api_thunk_base{0};
    std::size_t api_thunk_size = 0;
    FastThunkHandler fast_handler;
    // Execution generation: incremented on every uc_emu_start. capture()
    // stamps it into the context; restore() compares a baseline capture's
    // generation against the current one — a mismatch means nested guest
    // execution (a synchronous callback inside a handler) disturbed qemu
    // state between capture and restore, so the diff baseline is void and
    // the write must be full.
    std::uint64_t generation = 0;
    // Debug watchpoint (NARVAL_WATCH_ADDR): fires on every write into the
    // watched 4-byte window, printing the writing pc and value.
    uc_hook watch_hook_handle = 0;
    std::uint32_t watch_addr = 0;
    std::uint32_t watch_value = 0;
    // Debug flow trace (NARVAL_TRACE_FLOW): ring buffer of recent guest PCs,
    // dumped into the diagnostic on memory fault.
    bool trace_flow = std::getenv("NARVAL_TRACE_FLOW") != nullptr;
    // Debug pc sampler (NARVAL_PC_SAMPLE=N): prints the guest pc every N
    // instructions — localizes compute-bound spins without a full trace.
    std::uint64_t pc_sample_every = []() {
        const char* s = std::getenv("NARVAL_PC_SAMPLE");
        return s != nullptr ? std::strtoull(s, nullptr, 10) : 0ull;
    }();
    static constexpr std::size_t kFlowRingSize = 64;
    std::array<std::uint32_t, kFlowRingSize> flow_ring{};
    std::size_t flow_ring_pos = 0;

    std::uint32_t watch_read_addr = 0;
    uc_hook watch_read_hook_handle = 0;
    // NARVAL_POLL_ADDR: read the word every guest instruction and report the
    // pc at which it changes — catches corruption invisible to mem hooks.
    std::uint32_t poll_addr = 0;
    std::uint32_t poll_last = 0;

    static void watch_read_hook(
        uc_engine* uc,
        int /*type*/,
        std::uint64_t address,
        int size,
        std::int64_t /*value*/,
        void* user_data) {
        auto* impl = static_cast<Impl*>(user_data);
        if(address >= impl->watch_read_addr + 0x40 ||
           address + static_cast<std::uint32_t>(size) <= impl->watch_read_addr)
            return;
        std::uint32_t pc = 0;
        (void)uc_reg_read(uc, UC_ARM_REG_PC, &pc);
        std::uint32_t word = 0;
        (void)uc_mem_read(uc, address, &word, 4);
        fprintf(stderr, "[watch-read] pc=0x%08x read @0x%llx size=%d -> 0x%08x\n",
            pc, static_cast<unsigned long long>(address), size, word);
    }

    static void watch_hook(
        uc_engine* uc,
        int /*type*/,
        std::uint64_t address,
        int size,
        std::int64_t value,
        void* user_data) {
        auto* impl = static_cast<Impl*>(user_data);
        if(impl->watch_value != 0) {
            // Value mode (NARVAL_WATCH_VALUE): fire when the value appears
            // inside the stored bytes (catches strd-style wide stores).
            bool hit = false;
            for(int off = 0; off + 4 <= size; ++off) {
                if(static_cast<std::uint32_t>(
                       (value >> (8u * static_cast<unsigned>(off))) & 0xffffffffull) ==
                   impl->watch_value) {
                    hit = true;
                    break;
                }
            }
            if(!hit) return;
        } else {
            // Window: watch_addr .. watch_addr+0x40 (covers a pushed-reg frame).
            if(address >= impl->watch_addr + 0x40 ||
               address + static_cast<std::uint32_t>(size) <= impl->watch_addr)
                return;
        }
        std::uint32_t pc = 0;
        (void)uc_reg_read(uc, UC_ARM_REG_PC, &pc);
        fprintf(stderr, "[watch] pc=0x%08x write 0x%llx @0x%llx size=%d\n",
            pc, static_cast<unsigned long long>(value),
            static_cast<unsigned long long>(address), size);
    }

    ~Impl() {
        if(uc != nullptr) {
            memory.reset();
            (void)uc_close(uc);
        }
    }
};

void UnicornCpuEngine::code_hook(uc_engine* uc, std::uint64_t address, std::uint32_t size, void* user_data) {
    (void)size;
    auto* impl = static_cast<UnicornCpuEngine::Impl*>(user_data);
    ++impl->instructions_executed;
    // Budget enforcement lives in this hook rather than the uc_emu_start
    // count parameter: unicorn implements count>0 by registering its own
    // internal UC_HOOK_CODE, and *two* per-instruction hooks cost 2.4x
    // emulation speed (37.6M insn/s) while a single one is nearly free
    // (93-110M insn/s — measured thumb tight loop, Cortex-M4). UC_HOOK_MEM_INVALID
    // is event-driven and does not impose the second-hook tax, so the engine
    // must never run a second UC_HOOK_CODE — count is always passed as 0.
    if(impl->instructions_executed >= impl->budget_limit) {
        (void)uc_emu_stop(uc);
    }
    impl->last_hook_pc = static_cast<std::uint32_t>(address);
    if(impl->pc_sample_every != 0 && impl->instructions_executed % impl->pc_sample_every == 0) {
        fprintf(stderr, "[pcsample] pc=0x%08x\n", impl->last_hook_pc);
    }
    if(impl->trace_flow) {
        impl->flow_ring[impl->flow_ring_pos] = static_cast<std::uint32_t>(address);
        impl->flow_ring_pos = (impl->flow_ring_pos + 1) % Impl::kFlowRingSize;
    }
    if(impl->poll_addr != 0) {
        std::uint32_t word = 0;
        if(uc_mem_read(uc, impl->poll_addr, &word, 4) == UC_ERR_OK && word != impl->poll_last) {
            fprintf(stderr, "[poll] @0x%08x: %08x -> %08x at pc=0x%08x\n",
                impl->poll_addr, impl->poll_last, word, impl->last_hook_pc);
            impl->poll_last = word;
        }
    }
    if(impl->api_thunk_size != 0 &&
       address >= impl->api_thunk_base.value &&
       address < static_cast<std::uint64_t>(impl->api_thunk_base.value) + impl->api_thunk_size) {
        bool continue_running = false;
        if(impl->fast_handler) {
            // One batch crossing for the argument registers — the same
            // io logic as the full capture, a fifth of its width and none
            // of the fp bank.
            constexpr uc_arm_reg read_ids[6] = {
                UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                UC_ARM_REG_SP, UC_ARM_REG_LR};
            ThunkFastRegs regs;
            regs.thunk_pc = static_cast<std::uint32_t>(address);
            void* read_ptrs[6] = {&regs.r[0], &regs.r[1], &regs.r[2], &regs.r[3], &regs.sp, &regs.lr};
            int ids[6] = {read_ids[0], read_ids[1], read_ids[2], read_ids[3], read_ids[4], read_ids[5]};
            if(uc_reg_read_batch(uc, ids, read_ptrs, 6) == UC_ERR_OK) {
                FastThunkResult result = impl->fast_handler(regs);
                if(result.handled) {
                    std::uint32_t pc = result.handled ? (regs.lr | 1u) : 0;
                    uc_reg_write(uc, UC_ARM_REG_R0, &result.r0);
                    if(result.has_r1) uc_reg_write(uc, UC_ARM_REG_R1, &result.r1);
                    uc_reg_write(uc, UC_ARM_REG_PC, &pc);
                    continue_running = true;
                }
            }
        }
        if(!continue_running) {
            impl->api_thunk_hit = true;
            impl->api_thunk_hit_pc = static_cast<std::uint32_t>(address);
            (void)uc_emu_stop(uc);
        }
    }
}

bool UnicornCpuEngine::mem_invalid_hook(
    uc_engine*,
    int type,
    std::uint64_t address,
    int size,
    std::int64_t,
    void* user_data) {
    auto* impl = static_cast<UnicornCpuEngine::Impl*>(user_data);
    impl->mem_fault_seen = true;
    impl->mem_fault_address = static_cast<std::uint32_t>(address);
    impl->mem_fault_size = static_cast<std::uint32_t>(size);
    impl->mem_fault_write = type == UC_MEM_WRITE_UNMAPPED || type == UC_MEM_WRITE_PROT;
    return false;
}

UnicornCpuEngine::UnicornCpuEngine() : impl_(std::make_unique<Impl>()) {}

UnicornCpuEngine::~UnicornCpuEngine() = default;

Result<std::unique_ptr<UnicornCpuEngine>> UnicornCpuEngine::create() {
    std::unique_ptr<UnicornCpuEngine> engine(new UnicornCpuEngine());
    uc_engine* uc = nullptr;
    uc_err error = uc_open(UC_ARCH_ARM, static_cast<uc_mode>(UC_MODE_THUMB | UC_MODE_MCLASS), &uc);
    if(error != UC_ERR_OK) {
        return Result<std::unique_ptr<UnicornCpuEngine>>::failure(
            unicorn_error(ErrorCode::IoFailure, "uc_open", error));
    }

    error = uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_M4);
    if(error != UC_ERR_OK) {
        const std::string message = uc_strerror(error);
        (void)uc_close(uc);
        return Result<std::unique_ptr<UnicornCpuEngine>>::failure(
            Error::make(ErrorCode::Unsupported, "uc_ctl_set_cpu_model(Cortex-M4): " + message));
    }

    engine->impl_->uc = uc;
    engine->impl_->memory = std::make_unique<UnicornGuestMemory>(uc);
    error = uc_hook_add(
        uc,
        &engine->impl_->code_hook_handle,
        UC_HOOK_CODE,
        reinterpret_cast<void*>(&UnicornCpuEngine::code_hook),
        engine->impl_.get(),
        1,
        0);
    if(error != UC_ERR_OK) {
        const std::string message = uc_strerror(error);
        (void)uc_close(uc);
        engine->impl_->uc = nullptr;
        return Result<std::unique_ptr<UnicornCpuEngine>>::failure(
            Error::make(ErrorCode::IoFailure, "uc_hook_add(UC_HOOK_CODE): " + message));
    }

    uc_hook invalid_handle = 0;
    error = uc_hook_add(
        uc,
        &invalid_handle,
        UC_HOOK_MEM_INVALID,
        reinterpret_cast<void*>(&UnicornCpuEngine::mem_invalid_hook),
        engine->impl_.get(),
        1,
        0);
    if(error == UC_ERR_OK) {
        engine->impl_->mem_invalid_hook_handle = invalid_handle;
    }

    const char* watchv = std::getenv("NARVAL_WATCH_VALUE");
    const char* watch = std::getenv("NARVAL_WATCH_ADDR");
    if(watchv != nullptr) {
        engine->impl_->watch_value = static_cast<std::uint32_t>(std::strtoul(watchv, nullptr, 0));
    }
    if(watch != nullptr || watchv != nullptr) {
        if(watch != nullptr) {
            engine->impl_->watch_addr = static_cast<std::uint32_t>(std::strtoul(watch, nullptr, 0));
        }
        g_watch_addr = engine->impl_->watch_addr;
        g_watch_value = engine->impl_->watch_value;
        uc_hook watch_handle = 0;
        error = uc_hook_add(
            uc,
            &watch_handle,
            UC_HOOK_MEM_WRITE,
            reinterpret_cast<void*>(&Impl::watch_hook),
            engine->impl_.get(),
            1,
            0);
        if(error == UC_ERR_OK) engine->impl_->watch_hook_handle = watch_handle;
    }

    if(const char* polla = std::getenv("NARVAL_POLL_ADDR")) {
        engine->impl_->poll_addr =
            static_cast<std::uint32_t>(std::strtoul(polla, nullptr, 0));
    }

    if(const char* watchr = std::getenv("NARVAL_WATCH_READ")) {
        engine->impl_->watch_read_addr =
            static_cast<std::uint32_t>(std::strtoul(watchr, nullptr, 0));
        uc_hook rhook = 0;
        error = uc_hook_add(
            uc,
            &rhook,
            UC_HOOK_MEM_READ,
            reinterpret_cast<void*>(&Impl::watch_read_hook),
            engine->impl_.get(),
            1,
            0);
        if(error == UC_ERR_OK) engine->impl_->watch_read_hook_handle = rhook;
    }

    return Result<std::unique_ptr<UnicornCpuEngine>>::success(std::move(engine));
}

GuestMemory& UnicornCpuEngine::memory() {
    return *impl_->memory;
}

Result<void> UnicornCpuEngine::restore(const CpuContext& context, const CpuContext* baseline) {
    // Batched register io: each individual uc_reg_read/write crosses into
    // qemu with its own locking and dispatch, and a capture/restore pair is
    // ~100 crossings — measured as the dominant per-api-call cost for
    // io-heavy apps streaming assets through thousands of tiny storage reads
    // per frame (mode7_demo: ~2800 storage_file_read per slice). One batch
    // call per bank collapses the fixed cost to a single crossing.
    //
    // Selective write-back: when the caller knows which state qemu already
    // holds (baseline — the capture taken at dispatch entry), only the
    // registers a handler actually changed cross the boundary at all. The
    // common dispatch writes back exactly r0; the fp bank — whose batch is
    // the widest crossing of the cycle — almost never differs, because api
    // handlers read fp argument registers but essentially never write fp
    // state. Context switches pass no baseline and keep the full write.
    const bool selective = baseline != nullptr &&
        baseline->engine_generation != 0 &&
        baseline->engine_generation == impl_->generation;
    const std::uint32_t pc = context.pc & ~1u;
    const std::array<std::uint32_t, 5> core_values{
        context.sp, context.lr, pc, context.cpsr, context.fpscr};
    std::array<std::uint32_t, 5> base_core{};
    if(selective) {
        base_core = {baseline->sp, baseline->lr, baseline->pc & ~1u, baseline->cpsr, baseline->fpscr};
    }

    std::array<int, 13 + 5> write_regs{};
    std::array<void*, 13 + 5> write_vals{};
    std::size_t write_count = 0;
    // Values must outlive the batch call — the diffed subsets are copied
    // into this scratch because context.r entries are already stable
    // lvalues, but core_values is a local either way.
    std::array<std::uint32_t, 13 + 5> scratch{};
    for(std::size_t i = 0; i < context.r.size(); ++i) {
        if(selective && context.r[i] == baseline->r[i]) continue;
        scratch[write_count] = context.r[i];
        write_regs[write_count] = general_registers[i];
        write_vals[write_count] = &scratch[write_count];
        ++write_count;
    }
    for(std::size_t i = 0; i < 5; ++i) {
        if(selective && core_values[i] == base_core[i]) continue;
        scratch[write_count] = core_values[i];
        write_regs[write_count] = core_register_ids[i];
        write_vals[write_count] = &scratch[write_count];
        ++write_count;
    }
    if(write_count != 0) {
        uc_err error = uc_reg_write_batch(
            impl_->uc, write_regs.data(), write_vals.data(), static_cast<int>(write_count));
        if(error != UC_ERR_OK) return Result<void>::failure(unicorn_error(ErrorCode::IoFailure, "uc_reg_write_batch(core)", error));
    }

    bool fp_differs = !selective;
    if(selective) {
        for(std::size_t i = 0; i < context.s.size(); ++i) {
            if(context.s[i] != baseline->s[i]) { fp_differs = true; break; }
        }
    }
    if(fp_differs) {
        std::array<int, 32> fp_regs{};
        std::array<void*, 32> fp_vals{};
        for(std::size_t i = 0; i < context.s.size(); ++i) {
            fp_regs[i] = fp_register(i);
            fp_vals[i] = const_cast<std::uint32_t*>(&context.s[i]);
        }
        uc_err error = uc_reg_write_batch(
            impl_->uc, fp_regs.data(), fp_vals.data(), static_cast<int>(context.s.size()));
        if(error != UC_ERR_OK) return Result<void>::failure(unicorn_error(ErrorCode::IoFailure, "uc_reg_write_batch(fp)", error));
    }

    return Result<void>::success();
}

Result<CpuContext> UnicornCpuEngine::capture() const {
    CpuContext context;
    context.engine_generation = impl_->generation;
    std::array<int, 13 + 5> read_regs{};
    std::array<void*, 13 + 5> read_vals{};
    for(std::size_t i = 0; i < context.r.size(); ++i) {
        read_regs[i] = general_registers[i];
        read_vals[i] = &context.r[i];
    }
    for(std::size_t i = 0; i < 5; ++i) {
        read_regs[13 + i] = core_register_ids[i];
    }
    read_vals[13 + 0] = &context.sp;
    read_vals[13 + 1] = &context.lr;
    read_vals[13 + 2] = &context.pc;
    read_vals[13 + 3] = &context.cpsr;
    read_vals[13 + 4] = &context.fpscr;
    uc_err error = uc_reg_read_batch(
        impl_->uc, read_regs.data(), read_vals.data(), static_cast<int>(read_regs.size()));
    if(error != UC_ERR_OK) {
        return Result<CpuContext>::failure(unicorn_error(ErrorCode::IoFailure, "uc_reg_read_batch(core)", error));
    }
    context.pc &= ~1u;

    std::array<int, 32> fp_regs{};
    std::array<void*, 32> fp_vals{};
    for(std::size_t i = 0; i < context.s.size(); ++i) {
        fp_regs[i] = fp_register(i);
        fp_vals[i] = &context.s[i];
    }
    error = uc_reg_read_batch(
        impl_->uc, fp_regs.data(), fp_vals.data(), static_cast<int>(context.s.size()));
    if(error != UC_ERR_OK) {
        return Result<CpuContext>::failure(unicorn_error(ErrorCode::IoFailure, "uc_reg_read_batch(fp)", error));
    }

    return Result<CpuContext>::success(std::move(context));
}

void UnicornCpuEngine::set_fast_thunk_handler(FastThunkHandler handler) {
    impl_->fast_handler = std::move(handler);
}

Result<RunOutcome> UnicornCpuEngine::run_slice(RunBudget budget) {
    if(budget.max_instructions == 0) {
        return Result<RunOutcome>::failure(
            validation_error(ErrorCode::InvalidArgument, "run budget must allow at least one instruction"));
    }

    std::uint32_t start_pc = 0;
    uc_err error = uc_reg_read(impl_->uc, UC_ARM_REG_PC, &start_pc);
    if(error != UC_ERR_OK) {
        return Result<RunOutcome>::failure(unicorn_error(ErrorCode::IoFailure, "uc_reg_read(pc)", error));
    }
    start_pc &= ~1u;

    impl_->instructions_executed = 0;
    impl_->budget_limit = budget.max_instructions;
    impl_->last_hook_pc = start_pc;
    impl_->api_thunk_hit = false;
    impl_->api_thunk_hit_pc = 0;
    impl_->mem_fault_seen = false;
    impl_->mem_fault_address = 0;

    const std::uint32_t stop_pc = budget.stop_pc & ~1u;
    ++impl_->generation;
    error = uc_emu_start(
        impl_->uc,
        start_pc | 1u,
        budget.has_stop_pc ? stop_pc : 0,
        0,
        0);

    auto captured = capture();
    RunOutcome outcome;
    outcome.instructions_executed = impl_->instructions_executed;
    outcome.pc = captured ? captured.value().pc : impl_->last_hook_pc;

    if(impl_->api_thunk_hit) {
        outcome.reason = RunStopReason::ApiThunkHit;
        outcome.pc = impl_->api_thunk_hit_pc;
        return Result<RunOutcome>::success(outcome);
    }

    if(error == UC_ERR_OK) {
        if(budget.has_stop_pc && (outcome.pc & ~1u) == stop_pc) {
            outcome.reason = RunStopReason::Finished;
        } else {
            outcome.reason = RunStopReason::BudgetExhausted;
        }
        return Result<RunOutcome>::success(outcome);
    }

    // Backup thunk detection: the block hook intercepts thunk entries before
    // execution, but if execution ever reaches the udf inside a thunk anyway,
    // the invalid-instruction fault is itself the exact signal — unicorn
    // reports pc at the faulting instruction, which is the thunk entry.
    if(error == UC_ERR_INSN_INVALID && impl_->api_thunk_size != 0 &&
       outcome.pc >= impl_->api_thunk_base.value &&
       outcome.pc < static_cast<std::uint64_t>(impl_->api_thunk_base.value) + impl_->api_thunk_size) {
        outcome.reason = RunStopReason::ApiThunkHit;
        return Result<RunOutcome>::success(outcome);
    }

    switch(error) {
    case UC_ERR_READ_UNMAPPED:
    case UC_ERR_WRITE_UNMAPPED:
    case UC_ERR_FETCH_UNMAPPED:
    case UC_ERR_READ_PROT:
    case UC_ERR_WRITE_PROT:
    case UC_ERR_FETCH_PROT:
    case UC_ERR_READ_UNALIGNED:
    case UC_ERR_WRITE_UNALIGNED:
    case UC_ERR_FETCH_UNALIGNED:
        outcome.reason = RunStopReason::MemoryFault;
        break;
    case UC_ERR_INSN_INVALID:
        outcome.reason = RunStopReason::InvalidInstruction;
        break;
    default:
        outcome.reason = RunStopReason::EngineError;
        break;
    }
    std::string diagnostic = uc_strerror(error);
    if(impl_->mem_fault_seen) {
        char buffer[16];
        (void)snprintf(buffer, sizeof(buffer), "%08x", impl_->mem_fault_address);
        diagnostic += " at address 0x";
        diagnostic += buffer;
        diagnostic += impl_->mem_fault_write ? " (write, size " : " (read/fetch, size ";
        diagnostic += std::to_string(impl_->mem_fault_size);
        diagnostic += ")";
    }
    if(outcome.reason == RunStopReason::MemoryFault ||
       outcome.reason == RunStopReason::InvalidInstruction) {
        char regs[160];
        std::uint32_t rv[8] = {0};
        static const uc_arm_reg names[8] = {
            UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
            UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_LR, UC_ARM_REG_SP};
        for(int i = 0; i < 8; ++i) {
            uc_reg_read(impl_->uc, names[i], &rv[i]);
        }
        (void)snprintf(regs, sizeof(regs),
            " r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x lr=%08x sp=%08x",
            rv[0], rv[1], rv[2], rv[3], rv[4], rv[5], rv[6], rv[7]);
        diagnostic += regs;
        {
            // Dump stack words around sp — catches corrupted saved-reg slots.
            char membuf[256];
            std::size_t pos = 0;
            for(std::uint32_t off = 0; off < 0x40; off += 4) {
                std::uint32_t word = 0;
                if(uc_mem_read(impl_->uc, rv[7] + off, &word, 4) == UC_ERR_OK &&
                   pos + 24 < sizeof(membuf)) {
                    pos += static_cast<std::size_t>(snprintf(
                        membuf + pos, sizeof(membuf) - pos,
                        " %08x:%08x", rv[7] + off, word));
                }
            }
            diagnostic += " stack:";
            diagnostic += membuf;
            if(impl_->mem_fault_address != 0) {
                std::uint32_t word = 0;
                char addrbuf[64];
                if(uc_mem_read(impl_->uc, 0x3000ff88, &word, 4) == UC_ERR_OK) {
                    (void)snprintf(addrbuf, sizeof(addrbuf),
                        " mem@ff88=%08x", word);
                    diagnostic += addrbuf;
                }
            }
        }
        if(impl_->trace_flow) {
            diagnostic += " flow:";
            for(std::size_t i = 0; i < Impl::kFlowRingSize; ++i) {
                const std::size_t idx =
                    (impl_->flow_ring_pos + i) % Impl::kFlowRingSize;
                if(impl_->flow_ring[idx] == 0) continue;
                char pcbuf[12];
                (void)snprintf(pcbuf, sizeof(pcbuf), " %x", impl_->flow_ring[idx]);
                diagnostic += pcbuf;
            }
        }
    }
    outcome.diagnostic = diagnostic;
    if(impl_->mem_fault_seen) outcome.fault_address = impl_->mem_fault_address;
    return Result<RunOutcome>::success(outcome);
}

Result<void> UnicornCpuEngine::map_mmio(GuestPtr base, std::size_t size, MmioDevice& device) {
    const std::uint64_t end = static_cast<std::uint64_t>(base.value) + size;
    if(end > 0x100000000ull) {
        return Result<void>::failure(
            validation_error(ErrorCode::OutOfBounds, "MMIO window crosses guest address space end"));
    }
    if(size == 0) {
        return Result<void>::failure(
            validation_error(ErrorCode::InvalidArgument, "cannot map empty MMIO window"));
    }
    const uc_err error = uc_mmio_map(
        impl_->uc,
        base.value,
        size,
        [](uc_engine*, std::uint64_t offset, unsigned access_size, void* user_data) -> std::uint64_t {
            return static_cast<MmioDevice*>(user_data)->mmio_read(offset, access_size);
        },
        &device,
        [](uc_engine*, std::uint64_t offset, unsigned access_size, std::uint64_t value, void* user_data) {
            static_cast<MmioDevice*>(user_data)->mmio_write(offset, access_size, value);
        },
        &device);
    if(error != UC_ERR_OK) {
        return Result<void>::failure(unicorn_error(ErrorCode::MemoryConflict, "uc_mmio_map", error));
    }
    return Result<void>::success();
}

Result<void> UnicornCpuEngine::set_api_thunk_region(GuestPtr base, std::size_t size) {
    const std::uint64_t end = static_cast<std::uint64_t>(base.value) + size;
    if(end > 0x100000000ull) {
        return Result<void>::failure(
            validation_error(ErrorCode::OutOfBounds, "API thunk region crosses guest address space end"));
    }
    impl_->api_thunk_base = base;
    impl_->api_thunk_size = size;
    return Result<void>::success();
}

} // namespace narval
