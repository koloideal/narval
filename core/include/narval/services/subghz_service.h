#pragma once

#include <cstdint>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/handle_table.h>

namespace narval {

// Correct empty backend for sub-ghz. No phone carries a sub-ghz radio, so
// no bridge will ever exist — but the object lifecycle is real and device
// operations accept truthfully: transmissions radiate into air that is not
// there, reception hears silence. This keeps radio apps alive through
// their ui and configuration flows instead of memory-faulting on zero
// handles, which is the point of the empty-backend policy.
class SubGhzService {
public:
    explicit SubGhzService(HandleTable& handles);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

private:
    Result<void> nop(ApiInvocation& invocation);
    Result<void> return_true(ApiInvocation& invocation);
    Result<void> return_false(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> object_alloc(ApiInvocation& invocation);
    Result<void> object_free(ApiInvocation& invocation);

    HandleTable* handles_;
};

} // namespace narval
