#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <mutex>
#include <narval/domain/guest_ptr.h>
#include <optional>
#include <string>

namespace narval {

struct GuestWorkItem {
    GuestPtr function{0};
    std::array<std::uint32_t, 4> args{};
    std::uint8_t arg_count = 0;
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
