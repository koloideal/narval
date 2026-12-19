#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <narval/cpu/cpu_context.h>
#include <narval/runtime/execution_context.h>
#include <narval/domain/guest_ptr.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace narval {

class GuestMemory;

// Completion cell for guest callbacks whose return value matters to the
// host runtime (input consumed flags, navigation decisions). Written by the
// session when the callback finishes.
struct CallbackResult {
    bool done = false;
    std::uint32_t r0 = 0;
};

struct GuestWorkItem {
    // Argument value substituted with the guest address of stack_payload at invocation time.
    static constexpr std::uint32_t payload_arg_marker = 0xffffffffu;

    GuestPtr function{0};
    std::array<std::uint32_t, 4> args{};
    std::uint8_t arg_count = 0;
    std::vector<std::byte> stack_payload;
    std::string debug_name;
    // Host-side hook executed immediately before the guest invocation, e.g.
    // to reset per-frame rendering state at dispatch time rather than enqueue time.
    std::function<void()> prepare;
    // Lifetime gate evaluated at dispatch time (and again on resume): the
    // work queue outlives the objects its callbacks reference whenever guest
    // teardown frees gui state with draws still queued — firmware serializes
    // removal through the gui thread so a stale draw never fires there, and
    // the validator is what reproduces that invariant here. Returning false
    // drops the item silently.
    std::function<bool()> validate;
    // Host-side hook executed once the guest invocation fully completes
    // (not on suspension), e.g. to merge raw guest framebuffer writes made
    // through a materialized struct pointer back into the host canvas.
    std::function<void(GuestMemory&)> finish;
    std::shared_ptr<CallbackResult> result;
    // Captured cpu state when the callback was suspended mid-execution; its
    // presence means the invocation resumes rather than starts fresh.
    std::optional<CpuContext> suspended_context;
    // Present when the suspension is a blocking api wait rather than plain
    // budget exhaustion. result_value is written into r0 when the wait
    // completes.
    std::optional<WaitDescriptor> blocked_wait;
    std::uint32_t blocked_result = 0;
    // The shared callback stack is clobbered by any other callback that runs
    // while this one sleeps, so the live stack window is captured alongside
    // the cpu state and restored before resumption.
    std::vector<std::byte> saved_stack;
    std::uint32_t saved_stack_base = 0;
};

class GuestWorkQueue {
public:
    void push(GuestWorkItem item);
    void push_front(GuestWorkItem item);
    std::optional<GuestWorkItem> pop();
    bool empty() const;
    std::size_t size() const;

private:
    mutable std::mutex mutex_;
    std::deque<GuestWorkItem> items_;
};

} // namespace narval
