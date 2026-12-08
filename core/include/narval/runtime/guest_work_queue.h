#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <mutex>
#include <narval/domain/guest_ptr.h>
#include <optional>
#include <string>
#include <vector>

namespace narval {

struct GuestWorkItem {
    // Argument value substituted with the guest address of stack_payload at invocation time.
    static constexpr std::uint32_t payload_arg_marker = 0xffffffffu;

    GuestPtr function{0};
    std::array<std::uint32_t, 4> args{};
    std::uint8_t arg_count = 0;
    std::vector<std::byte> stack_payload;
    std::string debug_name;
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
