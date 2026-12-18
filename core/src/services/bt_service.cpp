#include <narval/services/bt_service.h>
#include <narval/application/fap_image_loader.h>

#include <cstring>

namespace narval {

namespace {

// SerialServiceEventType values, serial_service.h — the composite event
// passes type in r0, data pointer in r1, size in r2, context in r3.
constexpr std::uint32_t serial_event_data_received = 0;
constexpr std::uint32_t serial_event_data_sent = 1;
constexpr std::uint32_t serial_event_ble_reset_request = 2;

// BtStatus values, bt.h — status changed callback takes (status, context).
constexpr std::uint32_t bt_status_advertising = 2;
constexpr std::uint32_t bt_status_connected = 3;

// Firmware caps a single update_tx at BLE_SVC_SERIAL_DATA_LEN_MAX.
constexpr std::size_t serial_tx_len_max = 486;

} // namespace

BtService::BtService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue)
    : handles_(&handles), heap_(&heap), work_queue_(&work_queue) {
}

Result<void> BtService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (BtService::*)(ApiInvocation&)> handlers[] = {
        {"furi_hal_bt_start_advertising", &BtService::hal_start_advertising},
        {"furi_hal_bt_stop_advertising", &BtService::hal_stop_advertising},
        {"furi_hal_bt_init", &BtService::nop},
        // Firmware contract is bool success; returning false is an explicit
        // failure signal and apps crash on it deliberately (findmy). Correct
        // empty backend: the beacon accepts start/stop and simply never
        // transmits, exactly like idle hardware with no peers in range.
        {"furi_hal_bt_extra_beacon_start", &BtService::return_true},
        {"furi_hal_bt_extra_beacon_stop", &BtService::return_true},
        {"bt_set_status_changed_callback", &BtService::set_status_changed_callback},
        {"bt_disconnect", &BtService::bt_disconnect_impl},
        {"bt_forget_bonded_devices", &BtService::nop},
        {"bt_keys_storage_set_default_path", &BtService::nop},
        {"bt_keys_storage_set_storage_path", &BtService::nop},
        {"ble_event_dispatcher_register_svc_handler", &BtService::nop},
        {"ble_event_dispatcher_unregister_svc_handler", &BtService::nop},
        {"ble_gatt_service_add", &BtService::return_true},
        {"ble_gatt_service_delete", &BtService::return_true},
        {"ble_gatt_characteristic_init", &BtService::return_true},
        {"ble_gatt_characteristic_delete", &BtService::return_true},
        {"ble_gatt_characteristic_update", &BtService::return_true},
        {"ble_svc_battery_start", &BtService::return_true},
        {"ble_svc_battery_stop", &BtService::nop},
        {"ble_svc_dev_info_start", &BtService::return_true},
        {"ble_svc_dev_info_stop", &BtService::nop},
        // Serial service: the live slice. Low-level svc api and profile
        // wrapper share the single logical serial state, exactly like the
        // firmware's one serial gatt instance.
        {"ble_svc_serial_start", &BtService::svc_serial_start},
        {"ble_svc_serial_stop", &BtService::svc_serial_stop},
        {"ble_svc_serial_set_callbacks", &BtService::serial_set_callbacks},
        {"ble_svc_serial_update_tx", &BtService::serial_update_tx},
        {"ble_svc_serial_notify_buffer_is_empty", &BtService::serial_notify_buffer_is_empty},
        {"ble_svc_serial_set_rpc_active", &BtService::serial_set_rpc_active},
        {"ble_profile_serial_set_event_callback", &BtService::serial_set_callbacks},
        {"ble_profile_serial_tx", &BtService::serial_update_tx},
        {"ble_profile_serial_notify_buffer_is_empty", &BtService::serial_notify_buffer_is_empty},
        {"ble_profile_serial_set_rpc_active", &BtService::serial_set_rpc_active},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> BtService::populate_variables(const LoadedFapImage& image, GuestMemory& memory) {
    for(const auto& placement : image.api_import_plan.placements) {
        if(placement.kind != ApiSymbolKind::Variable) continue;
        if(placement.name != "ble_profile_serial") continue;
        if(placement.resolved_address.value == 0 || placement.backing_size < 12) continue;
        // FuriHalBleProfileTemplate is {start, stop, get_gap_config} — three
        // function pointers the guest never invokes because bt_profile_start
        // is host-implemented. Identity is the whole contract: apps pass the
        // variable's address into bt_profile_start, which stores it as
        // profile->config, and the inlined check_profile_type compares
        // pointer equality. Zeros keep that contract without fabricating
        // callable slots.
        const std::vector<std::byte> zeros(12, std::byte{0});
        (void)memory.write(placement.resolved_address, zeros);
    }
    return Result<void>::success();
}

void BtService::set_bridge(std::shared_ptr<BleSerialBridge> bridge) {
    bridge_ = std::move(bridge);
}

// ---------------------------------------------------------------- bridge in

void BtService::notify_central_connected(std::uint16_t mtu) {
    std::lock_guard lock(inject_mutex_);
    central_connected_ = true;
    connect_pending_ = true;
    if(mtu != 0) mtu_ = mtu;
}

void BtService::notify_central_disconnected() {
    std::lock_guard lock(inject_mutex_);
    central_connected_ = false;
    disconnect_pending_ = true;
}

void BtService::notify_mtu_changed(std::uint16_t mtu) {
    std::lock_guard lock(inject_mutex_);
    if(mtu != 0) mtu_ = mtu;
}

void BtService::notify_serial_rx(const std::vector<std::uint8_t>& bytes) {
    if(bytes.empty()) return;
    std::lock_guard lock(inject_mutex_);
    pending_rx_.push_back(bytes);
}

void BtService::notify_tx_confirmed() {
    std::lock_guard lock(inject_mutex_);
    tx_confirmed_pending_ += 1;
}

void BtService::notify_rpc_reset() {
    std::lock_guard lock(inject_mutex_);
    rpc_reset_pending_ = true;
}

// ---------------------------------------------------------------- pump out

void BtService::pump(GuestMemory& memory, std::uint32_t time_ms) {
    (void)time_ms;
    if(work_queue_ == nullptr) return;

    std::deque<std::vector<std::uint8_t>> rx_batch;
    std::size_t tx_confirmed = 0;
    bool rpc_reset = false;
    bool connected = false;
    bool disconnected = false;
    {
        std::lock_guard lock(inject_mutex_);
        rx_batch.swap(pending_rx_);
        tx_confirmed = tx_confirmed_pending_;
        tx_confirmed_pending_ = 0;
        rpc_reset = rpc_reset_pending_;
        rpc_reset_pending_ = false;
        connected = connect_pending_;
        connect_pending_ = false;
        disconnected = disconnect_pending_;
        disconnect_pending_ = false;
    }

    // Connection state transitions fire the bt status callback: apps gate
    // tx and re-arm the serial callback on BtStatusConnected because the
    // firmware rpc steals it — same lifecycle truth here.
    if(connected) fire_status_changed(memory, bt_status_connected);
    if(disconnected) fire_status_changed(memory, bt_status_advertising);

    if(serial_.callback == 0) {
        // Events with nobody listening drop exactly like firmware before
        // set_callbacks: the gatt write still acks, the bytes are gone.
        return;
    }

    for(auto& bytes : rx_batch) {
        // Decrement-only credit, firmware-verified: the callback's return
        // value is logged upstream and never fed back — refills are the
        // notify_buffer_is_empty path exclusively.
        const std::uint16_t len = static_cast<std::uint16_t>(bytes.size());
        serial_.bytes_ready = serial_.bytes_ready > len
            ? static_cast<std::uint16_t>(serial_.bytes_ready - len)
            : 0;
        GuestWorkItem item;
        item.function = GuestPtr{serial_.callback};
        item.args = {
            serial_event_data_received,
            GuestWorkItem::payload_arg_marker,
            static_cast<std::uint32_t>(len),
            serial_.context,
        };
        item.arg_count = 4;
        item.stack_payload.assign(
            reinterpret_cast<const std::byte*>(bytes.data()),
            reinterpret_cast<const std::byte*>(bytes.data()) + bytes.size());
        item.debug_name = "ble serial rx";
        work_queue_->push(std::move(item));
    }

    for(std::size_t i = 0; i < tx_confirmed; ++i) {
        GuestWorkItem item;
        item.function = GuestPtr{serial_.callback};
        item.args = {serial_event_data_sent, 0u, 0u, serial_.context};
        item.arg_count = 4;
        item.debug_name = "ble serial data sent";
        work_queue_->push(std::move(item));
    }

    if(rpc_reset) {
        GuestWorkItem item;
        item.function = GuestPtr{serial_.callback};
        item.args = {serial_event_ble_reset_request, 0u, 0u, serial_.context};
        item.arg_count = 4;
        item.debug_name = "ble serial reset request";
        work_queue_->push(std::move(item));
    }
}

void BtService::fire_status_changed(GuestMemory& memory, std::uint32_t status) {
    (void)memory;
    if(status_callback_ == 0 || work_queue_ == nullptr) return;
    GuestWorkItem item;
    item.function = GuestPtr{status_callback_};
    item.args = {status, status_context_, 0u, 0u};
    item.arg_count = 2;
    item.debug_name = "bt status changed";
    work_queue_->push(std::move(item));
}

void BtService::publish_credit() {
    if(bridge_) bridge_->update_flow_credit(serial_.buff_size);
}

// --------------------------------------------------------------- handlers

Result<void> BtService::nop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::return_true(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> BtService::return_false(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::object_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<BtObject>()));
    return Result<void>::success();
}

Result<void> BtService::object_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::hal_start_advertising(ApiInvocation& invocation) {
    advertising_ = true;
    if(bridge_) bridge_->start_advertising();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::hal_stop_advertising(ApiInvocation& invocation) {
    advertising_ = false;
    if(bridge_) bridge_->stop_advertising();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::set_status_changed_callback(ApiInvocation& invocation) {
    // bt_set_status_changed_callback(bt, callback, context) — stored now and
    // fired on real central connect/disconnect transitions through pump.
    status_callback_ = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    status_context_ = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::svc_serial_start(ApiInvocation& invocation) {
    // Object handle for lifecycle truthfulness; the state itself is the one
    // shared serial service, mirroring the firmware's single gatt instance.
    serial_.svc_started = true;
    if(bridge_) bridge_->start_advertising();
    invocation.set_result_u32(handles_->insert(std::make_shared<BtObject>()));
    return Result<void>::success();
}

Result<void> BtService::svc_serial_stop(ApiInvocation& invocation) {
    serial_.svc_started = false;
    serial_.callback = 0;
    serial_.callbacks_set = false;
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::serial_set_callbacks(ApiInvocation& invocation) {
    // (service_or_profile, buff_size, callback, context) — arg order verified
    // against serial_service.h and serial_profile.h, both apis share it.
    const std::uint32_t buff_size = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    serial_.callback = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    serial_.context = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    serial_.buff_size = static_cast<std::uint16_t>(buff_size & 0xffffu);
    serial_.bytes_ready = serial_.buff_size;
    serial_.callbacks_set = true;
    // Firmware publishes the credit as a big-endian u32 on the flow control
    // characteristic at arming time — the central's first credit grant.
    publish_credit();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::serial_update_tx(ApiInvocation& invocation) {
    // (service_or_profile, data_ptr, len): read the guest bytes and fragment
    // into mtu-sized indications. Firmware returns true even with no central
    // — the characteristic value updates locally and the indication simply
    // has nowhere to go — so the honest failure surface here is only the
    // guest memory read.
    const std::uint32_t data_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint32_t len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(len > serial_tx_len_max) len = serial_tx_len_max;
    if(data_ptr == 0 || len == 0) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{data_ptr}, len);
    if(!bytes) return Result<void>::failure(bytes.error());
    if(bridge_) {
        std::size_t mtu_payload = mtu_ > 3 ? static_cast<std::size_t>(mtu_ - 3) : 20;
        if(mtu_payload == 0) mtu_payload = 20;
        std::size_t offset = 0;
        while(offset < bytes.value().size()) {
            const std::size_t chunk_len = std::min(mtu_payload, bytes.value().size() - offset);
            std::vector<std::uint8_t> chunk(chunk_len);
            for(std::size_t i = 0; i < chunk_len; ++i) {
                chunk[i] = static_cast<std::uint8_t>(bytes.value()[offset + i]);
            }
            bridge_->send_indication(chunk);
            offset += chunk_len;
        }
    }
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> BtService::serial_notify_buffer_is_empty(ApiInvocation& invocation) {
    // Firmware refill semantics exactly: arms only when credit hit zero and
    // then restores the full buffer size, republishing the flow control
    // characteristic so the central may write again.
    if(serial_.bytes_ready == 0 && serial_.buff_size != 0) {
        serial_.bytes_ready = serial_.buff_size;
        publish_credit();
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::serial_set_rpc_active(ApiInvocation& invocation) {
    if(bridge_) bridge_->set_rpc_active(invocation.arg32(1).has_value() && invocation.arg32(1).value() != 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::bt_disconnect_impl(ApiInvocation& invocation) {
    if(bridge_) bridge_->disconnect();
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
