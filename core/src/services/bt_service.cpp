#include <narval/services/bt_service.h>

namespace narval {

BtService::BtService(HandleTable& handles) : handles_(&handles) {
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
        {"ble_profile_serial", &BtService::object_alloc},
        {"ble_profile_serial_set_event_callback", &BtService::nop},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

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
    // Truthful radio-up transition: the android bridge will plug in here.
    advertising_ = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::hal_stop_advertising(ApiInvocation& invocation) {
    advertising_ = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> BtService::set_status_changed_callback(ApiInvocation& invocation) {
    // Registered and stored implicitly; since the only transition the empty
    // backend ever performs is advertising start (handled before the app
    // registers in practice) and no central ever connects, the callback
    // never fires — same as idle hardware with a peer that never pairs.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
