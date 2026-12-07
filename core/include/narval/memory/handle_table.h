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
