#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <narval/cpu/cpu_context.h>
#include <narval/domain/guest_ptr.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace narval {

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
    std::shared_ptr<CallbackResult> result;
    // Captured cpu state when the callback was suspended mid-execution; its
    // presence means the invocation resumes rather than starts fresh.
    std::optional<CpuContext> suspended_context;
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
