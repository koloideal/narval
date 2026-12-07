#include <narval/runtime/guest_work_queue.h>

namespace narval {

void GuestWorkQueue::push(GuestWorkItem item) {
    std::lock_guard lock(mutex_);
    items_.push_back(std::move(item));
}

void GuestWorkQueue::push_front(GuestWorkItem item) {
    std::lock_guard lock(mutex_);
    items_.push_front(std::move(item));
}

std::optional<GuestWorkItem> GuestWorkQueue::pop() {
    std::lock_guard lock(mutex_);
    if(items_.empty()) return std::nullopt;
    auto item = std::move(items_.front());
    items_.pop_front();
    return item;
}

bool GuestWorkQueue::empty() const {
    std::lock_guard lock(mutex_);
    return items_.empty();
}

std::size_t GuestWorkQueue::size() const {
    std::lock_guard lock(mutex_);
    return items_.size();
}

} // namespace narval
