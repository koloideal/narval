#include <narval/services/subghz_service.h>

namespace narval {

SubGhzService::SubGhzService(HandleTable& handles) : handles_(&handles) {
}

Result<void> SubGhzService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (SubGhzService::*)(ApiInvocation&)> handlers[] = {
        {"subghz_devices_init", &SubGhzService::nop},
        {"subghz_devices_deinit", &SubGhzService::nop},
        {"subghz_devices_get_by_name", &SubGhzService::object_alloc},
        {"subghz_devices_begin", &SubGhzService::return_true},
        {"subghz_devices_end", &SubGhzService::nop},
        {"subghz_devices_reset", &SubGhzService::nop},
        {"subghz_devices_sleep", &SubGhzService::nop},
        {"subghz_devices_idle", &SubGhzService::nop},
        {"subghz_devices_load_preset", &SubGhzService::nop},
        {"subghz_devices_set_frequency", &SubGhzService::return_true},
        {"subghz_devices_write_packet", &SubGhzService::nop},
        {"subghz_devices_flush_tx", &SubGhzService::nop},
        {"subghz_devices_start_async_tx", &SubGhzService::return_true},
        {"subghz_devices_stop_async_tx", &SubGhzService::nop},
        {"subghz_devices_start_async_rx", &SubGhzService::nop},
        {"subghz_devices_stop_async_rx", &SubGhzService::nop},
        {"subghz_devices_is_frequency_valid", &SubGhzService::return_true},
        {"subghz_devices_set_tx_pin", &SubGhzService::nop},
        {"subghz_devices_get_data_gpio", &SubGhzService::object_alloc},
        {"furi_hal_bus_enable", &SubGhzService::nop},
        {"furi_hal_bus_disable", &SubGhzService::nop},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> SubGhzService::nop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::return_true(ApiInvocation& invocation) {
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> SubGhzService::return_false(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::object_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<std::uint32_t>(0)));
    return Result<void>::success();
}

Result<void> SubGhzService::object_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
