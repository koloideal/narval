#pragma once

#include <cstdint>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/handle_table.h>

namespace narval {

// Correct empty backend for bluetooth, mirroring the nfc policy: a flipper
// with the radio up, advertising honestly, and no central ever connecting.
// Advertising state transitions are truthful — apps that start advertising
// observe BtStatusAdvertising through the status callback because firmware
// fires it on transition, not only on connection. GATT service registration
// accepts and stores definitions as opaque handles; since no peer ever
// connects, no svc handler ever runs, which is exactly what idle hardware
// does. The android ble bridge (peripheral mode gatt server) is the
// documented next slice behind the same semantics.
class BtService {
public:
    explicit BtService(HandleTable& handles);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

private:
    struct BtObject {
        std::uint32_t kind = 0;
    };

    Result<void> nop(ApiInvocation& invocation);
    Result<void> return_true(ApiInvocation& invocation);
    Result<void> return_false(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> object_alloc(ApiInvocation& invocation);
    Result<void> object_free(ApiInvocation& invocation);
    Result<void> hal_start_advertising(ApiInvocation& invocation);
    Result<void> hal_stop_advertising(ApiInvocation& invocation);
    Result<void> set_status_changed_callback(ApiInvocation& invocation);

    HandleTable* handles_;
    bool advertising_ = false;
};

} // namespace narval
