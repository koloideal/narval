#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/application/fap_image_loader.h>
#include <narval/cpu/cpu_context.h>
#include <narval/cpu/cpu_engine.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/runtime/guest_work_queue.h>
#include <optional>
#include <span>

namespace narval {

struct RuntimeMemoryOptions {
    GuestPtr heap_base{0x20000000};
    std::size_t heap_size = 1024 * 1024;
    GuestPtr stack_base{0x30000000};
    // Generous floor: real furi threads share a large heap-backed stack
    // region; apps that overflow their manifest-declared stack (c5_lab,
    // can_commander) fault below the mapped window otherwise.
    std::size_t minimum_stack_size = 65536;
    std::uint32_t magic_return_pc = 0x00008000;
    GuestPtr callback_stack_base{0x30010000};
    std::size_t callback_stack_size = 4096;
};

enum class RuntimeSliceStatus {
    Suspended,
    Blocked,
    Finished,
    Failed,
};

struct RuntimeSliceResult {
    RuntimeSliceStatus status = RuntimeSliceStatus::Failed;
    std::uint64_t instructions_executed = 0;
    // True when the pump performed any guest-visible work (callback item,
    // thread slice, or main-context instructions). The Android loop uses
    // this to sleep only when the runtime is genuinely idle — an
    // unconditional per-pump sleep caps compute-heavy apps to single-digit
    // fps regardless of emulation speed.
    bool work_done = false;
    std::optional<std::uint32_t> return_value;
    std::optional<std::uint32_t> result_when_woken;
    std::optional<WaitDescriptor> wait;
    std::optional<std::string> diagnostic;
};

class RuntimeSession {
public:
    static Result<std::unique_ptr<RuntimeSession>> create(
        std::span<const std::byte> fap_bytes,
        CpuEngine& cpu,
        GuestMemory& memory,
        const ApiCatalog& catalog,
        const ApiDispatcher& dispatcher,
        FapLoadOptions load_options = {},
        RuntimeMemoryOptions memory_options = {},
        GuestPtr entry_args = GuestPtr{0});

    ~RuntimeSession();

    RuntimeSession(const RuntimeSession&) = delete;
    RuntimeSession& operator=(const RuntimeSession&) = delete;

    Result<RuntimeSliceResult> run_slice(std::uint64_t max_instructions);
    // Executes an arbitrary guest context (thread body) through the same API
    // dispatch machinery as the main context. The context object is mutated
    // in place and can be resumed later.
    Result<RuntimeSliceResult> run_context_slice(CpuContext& context, std::uint64_t max_instructions);
    std::uint32_t magic_return_pc() const;
    // Installed by the host: resolves whether a blocking wait is complete
    // for an arbitrary guest context, chaining the service-layer wait
    // satisfaction exactly like the main-context path does.
    std::function<std::optional<std::uint32_t>(const WaitDescriptor&, CpuContext&)> wait_satisfier;

    Result<bool> pump_guest_work(std::uint64_t max_instructions);
    void set_guest_work_queue(GuestWorkQueue& queue);
    // Enqueues externally-constructed resumable work (e.g. a nested
    // invocation that hit a blocking wait and must outlive its caller).
    void enqueue_guest_work(GuestWorkItem item);
    Result<void> wake_blocked(std::uint32_t result_override);
    const std::optional<WaitDescriptor>& blocked_wait() const;
    const CpuContext& main_context() const;

    const LoadedFapImage& image() const;
    GuestHeap& heap();
    bool finished() const;
    bool blocked() const;

private:
    RuntimeSession(
        LoadedFapImage image,
        GuestHeap heap,
        GuestPtr stack_base,
        std::size_t stack_size,
        CpuEngine& cpu,
        GuestMemory& memory,
        const ApiDispatcher& dispatcher,
        RuntimeMemoryOptions memory_options,
        GuestPtr entry_args);

    CpuContext make_initial_context() const;
    Result<RuntimeSliceResult> execute_context(CpuContext& context, std::uint64_t max_instructions);
    void mark_failed(std::string diagnostic);

    LoadedFapImage image_;
    GuestHeap heap_;
    GuestPtr stack_base_;
    std::size_t stack_size_ = 0;
    CpuEngine* cpu_;
    GuestMemory* memory_;
    const ApiDispatcher* dispatcher_;
    GuestWorkQueue* work_queue_ = nullptr;
    RuntimeMemoryOptions memory_options_;
    GuestPtr entry_args_;
    std::uint32_t empty_args_storage_ = 0;

    CpuContext context_;
    bool started_ = false;
    bool finished_ = false;
    bool blocked_ = false;
    bool failed_ = false;
    std::optional<WaitDescriptor> blocked_wait_;
    std::uint32_t blocked_result_ = 0;
    std::string failure_diagnostic_;

    // In-hook fast dispatch state. pending_fast_outcome_ holds the outcome
    // of a dispatch whose handler already ran inside the hook but which
    // blocked — execution then stops exactly as the classic path expects,
    // and execute_context consumes the slot instead of dispatching a second
    // time. Race-free by construction: the hook stops emulation immediately
    // after filling the slot, so no other dispatch can interleave.
    // fast_context_ is the scratch register file the hook-side handler
    // builds invocations on — separate from context_ because the hook fires
    // mid-slice while the outer loop's own context bookkeeping is live.
    std::optional<ApiDispatchOutcome> pending_fast_outcome_;
    CpuContext fast_context_{};

    // Crash trail: bounded ring of recent context entries and api dispatches,
    // dumped into the fault diagnostic. Always on — the cost is a handful of
    // deque pushes per api call — because device-only faults are otherwise
    // undebuggable: the register dump alone cannot say WHICH nested callback
    // or thread jumped to null.
    struct TrailEntry {
        std::string label;
        std::uint32_t pc = 0;
        std::uint32_t sp = 0;
        std::uint32_t lr = 0;
    };
    std::deque<TrailEntry> trail_;
    void trail_record(std::string label, const CpuContext& context);
    std::string trail_dump() const;
};

} // namespace narval
