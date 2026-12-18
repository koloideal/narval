#pragma once

#include <cstdint>
#include <memory>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>

namespace narval {

// Correct empty backend for sub-ghz. No phone carries a sub-ghz radio, so
// no bridge will ever exist — but the object lifecycle is real and device
// operations accept truthfully: transmissions radiate into air that is not
// there, reception hears silence. This keeps radio apps alive through
// their ui and configuration flows instead of memory-faulting on zero
// handles, which is the point of the empty-backend policy.
//
// subghz_devices_get_by_name serves a firmware-shaped SubGhzDevice struct
// ({name, interconnect}) from guest memory whose SubGhzDeviceInterconnect
// vtable entries are synthetic API thunks — guest blx into a vtable slot
// lands on the host just like an imported symbol.
class SubGhzService {
public:
    explicit SubGhzService(HandleTable& handles, GuestHeap* heap = nullptr);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

private:
    Result<void> nop(ApiInvocation& invocation);
    Result<void> return_true(ApiInvocation& invocation);
    Result<void> return_false(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> object_alloc(ApiInvocation& invocation);
    Result<void> object_free(ApiInvocation& invocation);
    Result<void> devices_get_by_name(ApiInvocation& invocation);
    Result<void> devices_get_rssi(ApiInvocation& invocation);
    Result<void> devices_get_name(ApiInvocation& invocation);
    Result<void> device_op_ok(ApiInvocation& invocation);
    Result<void> device_op_fail(ApiInvocation& invocation);
    Result<void> device_get_rssi(ApiInvocation& invocation);
    Result<void> device_get_data_gpio(ApiInvocation& invocation);
    std::uint32_t materialize_fake_device(ApiInvocation& invocation);

    // Empty-backend object states. The object lifecycle is real; radio
    // events simply never happen because the air is empty.
    struct WorkerState {
        bool running = false;
        std::uint32_t overrun_callback = 0;
        std::uint32_t pair_callback = 0;
        std::uint32_t context = 0;
        std::uint16_t filter = 30;
    };
    struct ReceiverState {
        std::uint32_t environment = 0;
        std::uint32_t rx_callback = 0;
        std::uint32_t rx_context = 0;
        std::uint32_t filter = 0;
    };
    struct TransmitterState {
        std::uint32_t environment = 0;
    };
    struct EnvironmentState {
        std::uint32_t registry = 0;
    };

    template<typename T>
    std::shared_ptr<T> object_arg(ApiInvocation& invocation);

    Result<void> environment_alloc(ApiInvocation& invocation);
    Result<void> receiver_alloc_init(ApiInvocation& invocation);
    Result<void> receiver_decode(ApiInvocation& invocation);
    Result<void> receiver_reset(ApiInvocation& invocation);
    Result<void> receiver_set_rx_callback(ApiInvocation& invocation);
    Result<void> receiver_set_filter(ApiInvocation& invocation);
    Result<void> transmitter_alloc_init(ApiInvocation& invocation);
    Result<void> transmitter_deserialize(ApiInvocation& invocation);
    Result<void> worker_alloc(ApiInvocation& invocation);
    Result<void> worker_is_running(ApiInvocation& invocation);
    Result<void> worker_start(ApiInvocation& invocation);
    Result<void> worker_stop(ApiInvocation& invocation);
    Result<void> worker_set_overrun_callback(ApiInvocation& invocation);
    Result<void> worker_set_pair_callback(ApiInvocation& invocation);
    Result<void> worker_set_context(ApiInvocation& invocation);
    Result<void> worker_set_filter(ApiInvocation& invocation);
    Result<void> blocks_add_bit(ApiInvocation& invocation);
    Result<void> blocks_reverse_key(ApiInvocation& invocation);
    Result<void> blocks_crc8(ApiInvocation& invocation);
    Result<void> registry_count(ApiInvocation& invocation);

    HandleTable* handles_;
    GuestHeap* heap_;
    std::uint32_t op_ok_thunk_ = 0;
    std::uint32_t op_fail_thunk_ = 0;
    std::uint32_t rssi_thunk_ = 0;
    std::uint32_t data_gpio_thunk_ = 0;
    std::uint32_t device_ptr_ = 0;
    std::uint32_t device_name_ptr_ = 0;
    std::uint32_t gpio_ptr_ = 0;
};

} // namespace narval
