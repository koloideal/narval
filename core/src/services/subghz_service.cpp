#include <narval/services/subghz_service.h>

namespace narval {

SubGhzService::SubGhzService(HandleTable& handles, GuestHeap* heap)
    : handles_(&handles), heap_(heap) {
}

Result<void> SubGhzService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (SubGhzService::*)(ApiInvocation&)> handlers[] = {
        {"subghz_devices_init", &SubGhzService::nop},
        {"subghz_devices_deinit", &SubGhzService::nop},
        {"subghz_devices_get_by_name", &SubGhzService::devices_get_by_name},
        {"subghz_devices_get_name", &SubGhzService::devices_get_name},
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
        {"subghz_devices_get_data_gpio", &SubGhzService::device_get_data_gpio},
        {"furi_hal_bus_enable", &SubGhzService::nop},
        {"furi_hal_bus_disable", &SubGhzService::nop},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    // Synthetic thunks for the fake radio device vtable: guests call raw
    // interconnect slots, so the addresses must route through dispatch.
    op_ok_thunk_ = dispatcher.register_synthetic_thunk(
        "subghz_device_op_ok", [this](ApiInvocation& i) { return device_op_ok(i); }).value;
    op_fail_thunk_ = dispatcher.register_synthetic_thunk(
        "subghz_device_op_fail", [this](ApiInvocation& i) { return device_op_fail(i); }).value;
    rssi_thunk_ = dispatcher.register_synthetic_thunk(
        "subghz_device_get_rssi", [this](ApiInvocation& i) { return device_get_rssi(i); }).value;
    data_gpio_thunk_ = dispatcher.register_synthetic_thunk(
        "subghz_device_get_data_gpio", [this](ApiInvocation& i) { return device_get_data_gpio(i); }).value;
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

Result<void> SubGhzService::device_op_ok(ApiInvocation& invocation) {
    // begin/is_connect/set_tx/start_async_* succeed; void slots ignore it.
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> SubGhzService::device_op_fail(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::device_get_rssi(ApiInvocation& invocation) {
    // -68.0f bit pattern — a believable idle-channel reading.
    invocation.set_result_u32(0xc2880000u);
    return Result<void>::success();
}

Result<void> SubGhzService::device_get_data_gpio(ApiInvocation& invocation) {
    invocation.set_result_u32(gpio_ptr_);
    return Result<void>::success();
}

std::uint32_t SubGhzService::materialize_fake_device(ApiInvocation& invocation) {
    if(device_ptr_ != 0) return device_ptr_;
    // GpioPin { GPIO_TypeDef* port; uint16_t pin } — point at GPIOA pin 4
    // (CC1101 GDO0 lives on PB in real hardware; any plausible pin is fine
    // for the empty backend since nothing electrically exists).
    auto gpio = heap_->allocate(8, 4);
    auto name = heap_->allocate(16, 4);
    auto interconnect = heap_->allocate(26 * 4, 4);
    auto device = heap_->allocate(8, 4);
    if(!gpio || !name || !interconnect || !device) return 0;
    gpio_ptr_ = gpio.value().value;
    device_name_ptr_ = name.value().value;
    std::vector<std::byte> bytes(8, std::byte{0});
    const auto w32 = [&bytes](std::size_t off, std::uint32_t v) {
        for(int i = 0; i < 4; ++i) {
            bytes[off + i] = static_cast<std::byte>((v >> (8u * i)) & 0xffu);
        }
    };
    w32(0, 0x48000000u); // GPIOA
    w32(4, 4);
    (void)invocation.memory().write(GuestPtr{gpio_ptr_}, bytes);
    const char dev_name[] = "cc1101_int";
    std::vector<std::byte> name_bytes(sizeof(dev_name), std::byte{0});
    for(std::size_t i = 0; i < sizeof(dev_name); ++i) {
        name_bytes[i] = static_cast<std::byte>(dev_name[i]);
    }
    (void)invocation.memory().write(GuestPtr{device_name_ptr_}, name_bytes);
    // SubGhzDeviceInterconnect vtable — 26 slots in firmware order:
    // begin,end,is_connect,reset,sleep,idle,load_preset,set_frequency,
    // is_frequency_valid,set_async_mirror_pin,get_data_gpio,set_tx,flush_tx,
    // start_async_tx,is_async_complete_tx,stop_async_tx,set_rx,flush_rx,
    // start_async_rx,stop_async_rx,get_rssi,get_lqi,rx_pipe_not_empty,
    // is_rx_data_crc_valid,read_packet,write_packet.
    std::vector<std::byte> vtable(26 * 4, std::byte{0});
    for(int slot = 0; slot < 26; ++slot) {
        std::uint32_t fn = op_ok_thunk_;
        if(slot == 10) fn = data_gpio_thunk_;
        if(slot == 20) fn = rssi_thunk_;
        for(int i = 0; i < 4; ++i) {
            vtable[slot * 4 + i] = static_cast<std::byte>((fn >> (8u * i)) & 0xffu);
        }
    }
    (void)invocation.memory().write(GuestPtr{interconnect.value().value}, vtable);
    std::fill(bytes.begin(), bytes.end(), std::byte{0});
    w32(0, device_name_ptr_);
    w32(4, interconnect.value().value);
    (void)invocation.memory().write(GuestPtr{device.value().value}, bytes);
    device_ptr_ = device.value().value;
    return device_ptr_;
}

Result<void> SubGhzService::devices_get_by_name(ApiInvocation& invocation) {
    auto name_ptr = invocation.arg32(0);
    if(!name_ptr || name_ptr.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(materialize_fake_device(invocation));
    return Result<void>::success();
}

Result<void> SubGhzService::devices_get_name(ApiInvocation& invocation) {
    invocation.set_result_u32(device_name_ptr_);
    return Result<void>::success();
}

} // namespace narval
