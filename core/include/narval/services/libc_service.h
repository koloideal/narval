#pragma once

#include <cstdint>
#include <narval/api/api_dispatcher.h>
#include <narval/memory/guest_heap.h>

namespace narval {

class LibcService {
public:
    explicit LibcService(GuestHeap& heap);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

private:
    Result<void> malloc(ApiInvocation& invocation);
    Result<void> calloc(ApiInvocation& invocation);
    Result<void> realloc(ApiInvocation& invocation);
    Result<void> free(ApiInvocation& invocation);
    Result<void> memset(ApiInvocation& invocation);
    Result<void> memcpy(ApiInvocation& invocation);
    Result<void> memmove(ApiInvocation& invocation);
    Result<void> memcmp(ApiInvocation& invocation);
    Result<void> rand(ApiInvocation& invocation);
    Result<void> snprintf(ApiInvocation& invocation);

    GuestHeap* heap_;
    std::uint32_t random_state_ = 0x6d2b79f5u;
};

} // namespace narval
