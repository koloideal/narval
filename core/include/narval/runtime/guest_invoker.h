#pragma once

#include <array>
#include <cstdint>
#include <narval/domain/error.h>

namespace narval {

// Synchronous guest invocation for firmware APIs that call application
// callbacks and need the return value immediately (scene manager events,
// comparison callbacks). Safe at the API dispatch boundary because guest
// execution is already stopped at the thunk; the nested slice runs on a
// dedicated stack per recursion depth.
class GuestInvoker {
public:
    virtual ~GuestInvoker() = default;
    virtual Result<std::uint32_t> invoke_sync(
        std::uint32_t function,
        std::array<std::uint32_t, 4> args,
        std::uint8_t arg_count) = 0;
};

} // namespace narval
