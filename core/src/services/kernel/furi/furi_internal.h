#pragma once

// Shared internals of the FuriService module translation units. The service
// class is one unit; its implementation is split along the firmware's own
// module seams (string, sync, threads, timers, pubsub, hal, path), and this
// helper is common to every seam.

#include <cstddef>
#include <narval/api/api_invocation.h>
#include <narval/domain/error.h>

namespace narval {

inline Result<std::uint32_t> arg(ApiInvocation& invocation, std::size_t index) {
    return invocation.arg32(index);
}

inline Result<void> invalid_timer() {
    return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "invalid timer handle"));
}

} // namespace narval
