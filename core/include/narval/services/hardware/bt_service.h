#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/guest_memory.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/runtime/guest_invoker.h>

namespace narval {

struct LoadedFapImage;

// Bluetooth service: correct object model plus the live serial slice —
// the flipper serial gatt profile bridged to a real android ble peripheral.
//
// Model per the hardware policy, mirroring the nfc bridge: a flipper whose
// radio advertises honestly. With no central connected the service is the
// correct empty backend — tx accepts and goes nowhere, no event ever fires,
// exactly like idle hardware with no peer in range. When the android bridge
// reports a central, rx bytes materialize as SerialServiceEvent callbacks
// on the runtime thread through pump(), never from the injecting thread.
//
// Firmware-verified semantics (targets/f7/ble_glue/services/serial_service.c):
// - rx credit is decrement-only: bytes_ready_to_receive shrinks by the
//   received length and the callback's return value is merely logged —
//   refills happen exclusively through notify_buffer_is_empty, which arms
//   only when credit hit exactly zero and then restores the full buff_size.
// - the SerialServiceEvent callback abi: 12-byte composite in r0-r2
//   (event type, buffer pointer, size), context in r3.
class BtService {
public:
    BtService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

    // Variable backing: ble_profile_serial is an imported template struct
    // whose identity applications pass into bt_profile_start and compare
    // through the inlined check_profile_type. Content slots stay zero —
    // narval implements the start logic host-side, so the template's
    // function pointers are never guest-invoked.
    Result<void> populate_variables(const LoadedFapImage& image, GuestMemory& memory);

    // Runtime pump hook: materializes injected central events into guest
    // callbacks. Must run on the runtime thread.
    void pump(GuestMemory& memory, std::uint32_t time_ms);

    // Host bridge port: the android ble peripheral implementation. Null on
    // cli — the correct empty backend. send_indication blocks until the
    // central confirms, which is truthful: air-interface round trips cost
    // the same milliseconds on hardware, same argument as live nfc frames.
    class BleSerialBridge {
    public:
        virtual ~BleSerialBridge() = default;
        virtual void start_advertising() = 0;
        virtual void stop_advertising() = 0;
        virtual bool send_indication(const std::vector<std::uint8_t>& chunk) = 0;
        virtual void update_flow_credit(std::uint32_t bytes) = 0;
        virtual void set_rpc_active(bool active) = 0;
        virtual void disconnect() = 0;

        // Generic gatt server surface — the dynamic-services half of the
        // firmware ble model. Extra-service profiles (hid, custom gatt)
        // register services and characteristics at runtime; the bridge
        // materializes them in the android peripheral. Default no-ops keep
        // serial-only bridges valid: a peripheral that never materializes
        // custom services is the correct empty backend for them.
        virtual void gatt_reset() {}
        virtual void gatt_add_service(
            const std::vector<std::uint8_t>& uuid, std::uint16_t svc_handle) {
            (void)uuid; (void)svc_handle;
        }
        virtual void gatt_add_characteristic(
            std::uint16_t svc_handle,
            std::uint16_t char_handle,
            const std::vector<std::uint8_t>& uuid,
            std::uint8_t properties,
            bool notify_capable,
            const std::vector<std::uint8_t>& initial_value) {
            (void)svc_handle; (void)char_handle; (void)uuid;
            (void)properties; (void)notify_capable; (void)initial_value;
        }
        virtual void gatt_update_characteristic(
            std::uint16_t char_handle, const std::vector<std::uint8_t>& value) {
            (void)char_handle; (void)value;
        }
    };
    void set_bridge(std::shared_ptr<BleSerialBridge> bridge);
    void set_guest_invoker(GuestInvoker* invoker) { invoker_ = invoker; }

    // Bridge injection entry points: binder-thread safe, field state only.
    void notify_central_connected(std::uint16_t mtu);
    void notify_central_disconnected();
    void notify_mtu_changed(std::uint16_t mtu);
    void notify_serial_rx(const std::vector<std::uint8_t>& bytes);
    void notify_tx_confirmed();
    void notify_rpc_reset();

private:
    struct BtObject {
        std::uint32_t kind = 0;
    };

    // Single logical serial service, mirroring the firmware reality of one
    // serial gatt instance: both the low-level svc api and the profile
    // wrapper funnel into this state regardless of which object handle the
    // application holds.
    struct SerialState {
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        std::uint16_t buff_size = 0;
        std::uint16_t bytes_ready = 0;
        bool callbacks_set = false;
        bool svc_started = false;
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
    Result<void> svc_serial_start(ApiInvocation& invocation);
    Result<void> svc_serial_stop(ApiInvocation& invocation);
    Result<void> serial_set_callbacks(ApiInvocation& invocation);
    Result<void> serial_update_tx(ApiInvocation& invocation);
    Result<void> serial_notify_buffer_is_empty(ApiInvocation& invocation);
    Result<void> serial_set_rpc_active(ApiInvocation& invocation);
    Result<void> bt_disconnect_impl(ApiInvocation& invocation);
    Result<void> gatt_service_add(ApiInvocation& invocation);
    Result<void> gatt_characteristic_init(ApiInvocation& invocation);
    Result<void> gatt_characteristic_update(ApiInvocation& invocation);
    Result<void> gatt_characteristic_delete(ApiInvocation& invocation);

    // Captured gatt server model: what the guest registered through the
    // ble_gatt_* api, mirrored service-for-service with the firmware layout.
    struct GattCharacteristic {
        std::uint16_t svc_handle = 0;
        std::uint16_t char_handle = 0;
        std::uint16_t descriptor_handle = 0;
        std::uint32_t params_copy = 0;  // guest ptr to the malloc'd copy
        std::vector<std::uint8_t> uuid;
        std::uint8_t properties = 0;
        bool data_is_callback = false;
        std::uint32_t data_source = 0;   // fixed.ptr or callback.fn
        std::uint32_t data_length_or_context = 0;
    };

    // Reads the current value of a characteristic honouring the firmware
    // data-source contract: fixed ptr (+ optional source override) or the
    // guest callback invoked synchronously. Empty optional when unreadable.
    void gatt_reset_state();
    std::uint16_t gatt_alloc_handle();

    void publish_credit();
    void fire_status_changed(GuestMemory& memory, std::uint32_t status);

    HandleTable* handles_;
    GuestHeap* heap_;
    GuestWorkQueue* work_queue_;
    std::shared_ptr<BleSerialBridge> bridge_;
    SerialState serial_;
    GuestInvoker* invoker_ = nullptr;
    std::uint16_t next_gatt_handle_ = 1;
    std::vector<std::pair<std::vector<std::uint8_t>, std::uint16_t>> gatt_services_;
    std::vector<GattCharacteristic> gatt_characteristics_;
    bool advertising_ = false;
    std::uint32_t status_callback_ = 0;
    std::uint32_t status_context_ = 0;

    // Injected state: written by bridge threads under the mutex, consumed
    // by pump on the runtime thread. Mirrors the nfc threading model —
    // nothing here touches guest memory outside pump.
    std::mutex inject_mutex_;
    bool central_connected_ = false;
    bool connect_pending_ = false;
    bool disconnect_pending_ = false;
    std::uint16_t mtu_ = 23;
    std::deque<std::vector<std::uint8_t>> pending_rx_;
    std::size_t tx_confirmed_pending_ = 0;
    bool rpc_reset_pending_ = false;
};

} // namespace narval
