#pragma once

#include <cstddef>
#include <narval/domain/error.h>
#include <narval/domain/guest_ptr.h>
#include <narval/memory/guest_memory.h>
#include <string>

namespace narval {

Result<std::string> read_guest_cstring(
    const GuestMemory& memory,
    GuestPtr address,
    std::size_t max_length = 4096);

Result<void> write_guest_cstring(
    GuestMemory& memory,
    GuestPtr address,
    const std::string& value,
    std::size_t capacity);

} // namespace narval
