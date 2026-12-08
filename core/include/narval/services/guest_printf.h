#pragma once

#include <narval/api/api_invocation.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>
#include <string>

namespace narval {

// printf-style formatting against variadic arguments read from the guest
// register/stack state. %s/%p read through guest memory, never host memory.
Result<std::string> format_guest_printf(
    ApiInvocation& invocation,
    GuestPtr format_ptr,
    std::size_t first_vararg);

} // namespace narval
