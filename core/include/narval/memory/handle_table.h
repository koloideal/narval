#pragma once

#include <cstdint>
#include <memory>
#include <narval/domain/error.h>
#include <typeindex>
#include <unordered_map>

namespace narval {

class HandleTable {
public:
    template<typename T>
    std::uint32_t insert(std::shared_ptr<T> object) {
        const std::uint32_t handle = next_++;
        if(next_ == 0) next_ = 1;
        entries_.emplace(handle, Entry{std::type_index(typeid(T)), std::move(object)});
        return handle;
    }

    template<typename T>
    std::shared_ptr<T> get(std::uint32_t handle) const {
        const auto it = entries_.find(handle);
        if(it == entries_.end() || it->second.type != std::type_index(typeid(T))) return nullptr;
        return std::static_pointer_cast<T>(it->second.object);
    }

    bool remove(std::uint32_t handle) {
        return entries_.erase(handle) != 0;
    }

    bool contains(std::uint32_t handle) const {
        return entries_.find(handle) != entries_.end();
    }

    // Handles are issued monotonically and never reused, so every value in
    // [1, next_) was a live object at some point — including ones already
    // removed through their proper free api. Firmware represents these same
    // objects as heap pointers and a stale libc-free there is a silently
    // tolerated double-free, so the tombstone test is the faithful one.
    bool was_issued(std::uint32_t handle) const {
        return handle != 0 && handle < next_;
    }


    template<typename T, typename Fn>
    void for_each(Fn&& callback) const {
        for(const auto& [handle, entry] : entries_) {
            if(entry.type != std::type_index(typeid(T))) continue;
            callback(handle, std::static_pointer_cast<T>(entry.object));
        }
    }

    std::size_t size() const {
        return entries_.size();
    }

private:
    struct Entry {
        std::type_index type;
        std::shared_ptr<void> object;
    };

    std::uint32_t next_ = 1;
    std::unordered_map<std::uint32_t, Entry> entries_;
};

} // namespace narval
