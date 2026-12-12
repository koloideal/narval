#pragma once

#include <narval/api/api_invocation.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_memory.h>
#include <string>

namespace narval {

// printf-style formatting with the observable semantics of the firmware's
// printf_tiny (what every fap gets through the __wrap_*printf symbols):
// flags, width and precision including '*', hh/h/l/ll/j/z/t lengths,
// d i u x X o b c s p f F e E g G and %%; unknown conversions print the
// conversion character itself. %s/%p read through guest memory only.

// Variadic call: arguments continue from argument slot `first_vararg` in
// r0-r3 and then the guest stack, with AAPCS 8-byte alignment for 64-bit
// values (long long and double — variadic floats always travel in core
// registers, even under the hard-float ABI).
Result<std::string> format_guest_printf(
    ApiInvocation& invocation,
    GuestPtr format_ptr,
    std::size_t first_vararg);

// v*printf call: `va_list` is the AAPCS `struct { void* __ap; }` passed by
// value, i.e. a guest pointer to the next argument in memory.
Result<std::string> format_guest_vprintf(
    ApiInvocation& invocation,
    GuestPtr format_ptr,
    GuestPtr va_list);

} // namespace narval
