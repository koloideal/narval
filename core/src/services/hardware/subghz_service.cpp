#include <cstring>
#include <narval/services/hardware/subghz_service.h>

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
        {"subghz_devices_set_rx", &SubGhzService::nop},
        {"subghz_devices_set_tx", &SubGhzService::return_true},
        {"subghz_devices_flush_rx", &SubGhzService::nop},
        {"subghz_devices_is_async_complete_tx", &SubGhzService::return_true},
        {"subghz_devices_get_rssi", &SubGhzService::devices_get_rssi},
        {"subghz_devices_get_data_gpio", &SubGhzService::device_get_data_gpio},
        {"furi_hal_bus_enable", &SubGhzService::nop},
        {"furi_hal_bus_disable", &SubGhzService::nop},
        {"subghz_environment_alloc", &SubGhzService::environment_alloc},
        {"subghz_environment_free", &SubGhzService::object_free},
        {"subghz_environment_set_protocol_registry", &SubGhzService::nop},
        {"subghz_environment_load_keystore", &SubGhzService::return_true},
        {"subghz_environment_set_keystore_file_name", &SubGhzService::nop},
        {"subghz_environment_set_alutech_at_4n_rainbow_table_file_name", &SubGhzService::nop},
        {"subghz_environment_set_came_atomo_rainbow_table_file_name", &SubGhzService::nop},
        {"subghz_environment_set_nice_flor_s_rainbow_table_file_name", &SubGhzService::nop},
        {"subghz_environment_get_protocol_name_registry", &SubGhzService::return_zero},
        {"subghz_receiver_alloc_init", &SubGhzService::receiver_alloc_init},
        {"subghz_receiver_free", &SubGhzService::object_free},
        {"subghz_receiver_decode", &SubGhzService::receiver_decode},
        {"subghz_receiver_reset", &SubGhzService::receiver_reset},
        {"subghz_receiver_set_rx_callback", &SubGhzService::receiver_set_rx_callback},
        {"subghz_receiver_set_filter", &SubGhzService::receiver_set_filter},
        {"subghz_receiver_search_decoder_base_by_name", &SubGhzService::return_zero},
        {"subghz_transmitter_alloc_init", &SubGhzService::transmitter_alloc_init},
        {"subghz_transmitter_free", &SubGhzService::object_free},
        {"subghz_transmitter_deserialize", &SubGhzService::transmitter_deserialize},
        {"subghz_transmitter_yield", &SubGhzService::return_zero},
        {"subghz_transmitter_stop", &SubGhzService::return_zero},
        {"subghz_transmitter_get_protocol_instance", &SubGhzService::return_zero},
        {"subghz_worker_alloc", &SubGhzService::worker_alloc},
        {"subghz_worker_free", &SubGhzService::object_free},
        {"subghz_worker_is_running", &SubGhzService::worker_is_running},
        {"subghz_worker_start", &SubGhzService::worker_start},
        {"subghz_worker_stop", &SubGhzService::worker_stop},
        {"subghz_worker_set_overrun_callback", &SubGhzService::worker_set_overrun_callback},
        {"subghz_worker_set_pair_callback", &SubGhzService::worker_set_pair_callback},
        {"subghz_worker_set_context", &SubGhzService::worker_set_context},
        {"subghz_worker_set_filter", &SubGhzService::worker_set_filter},
        {"subghz_worker_rx_callback", &SubGhzService::nop},
        {"subghz_protocol_registry_count", &SubGhzService::registry_count},
        {"subghz_protocol_registry_get_by_index", &SubGhzService::return_zero},
        {"subghz_protocol_registry_get_by_name", &SubGhzService::return_zero},
        {"subghz_protocol_blocks_add_bit", &SubGhzService::blocks_add_bit},
        {"subghz_protocol_blocks_reverse_key", &SubGhzService::blocks_reverse_key},
        {"subghz_protocol_blocks_crc8", &SubGhzService::blocks_crc8},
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

Result<void> SubGhzService::devices_get_rssi(ApiInvocation& invocation) {
    // Empty-air noise floor in dBm, returned as raw float bits in r0.
    const float rssi = -110.0f;
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(rssi));
    std::memcpy(&bits, &rssi, sizeof(bits));
    invocation.set_result_u32(bits);
    return Result<void>::success();
}

Result<void> SubGhzService::devices_get_name(ApiInvocation& invocation) {
    invocation.set_result_u32(device_name_ptr_);
    return Result<void>::success();
}

template<typename T>
std::shared_ptr<T> SubGhzService::object_arg(ApiInvocation& invocation) {
    return handles_->get<T>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
}

Result<void> SubGhzService::environment_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<EnvironmentState>()));
    return Result<void>::success();
}

Result<void> SubGhzService::receiver_alloc_init(ApiInvocation& invocation) {
    auto state = std::make_shared<ReceiverState>();
    auto env = invocation.arg32(0);
    state->environment = env.has_value() ? env.value() : 0;
    invocation.set_result_u32(handles_->insert(std::move(state)));
    return Result<void>::success();
}

Result<void> SubGhzService::receiver_decode(ApiInvocation& invocation) {
    // Feeding levels into the decoder is meaningful work only when a real
    // radio produced them; with empty air the protocol state machines
    // simply never reach a match. Accepting the call silently is the
    // correct empty-backend answer either way.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::receiver_reset(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::receiver_set_rx_callback(ApiInvocation& invocation) {
    auto receiver = object_arg<ReceiverState>(invocation);
    if(receiver) {
        auto cb = invocation.arg32(1);
        auto ctx = invocation.arg32(2);
        receiver->rx_callback = cb.has_value() ? cb.value() : 0;
        receiver->rx_context = ctx.has_value() ? ctx.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::receiver_set_filter(ApiInvocation& invocation) {
    auto receiver = object_arg<ReceiverState>(invocation);
    if(receiver) {
        auto filter = invocation.arg32(1);
        receiver->filter = filter.has_value() ? filter.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::transmitter_alloc_init(ApiInvocation& invocation) {
    auto state = std::make_shared<TransmitterState>();
    auto env = invocation.arg32(0);
    state->environment = env.has_value() ? env.value() : 0;
    invocation.set_result_u32(handles_->insert(std::move(state)));
    return Result<void>::success();
}

Result<void> SubGhzService::transmitter_deserialize(ApiInvocation& invocation) {
    // The transmission is accepted; it radiates into air that is not there.
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<WorkerState>()));
    return Result<void>::success();
}

Result<void> SubGhzService::worker_is_running(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    invocation.set_result_u32(worker && worker->running ? 1 : 0);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_start(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    if(worker) worker->running = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_stop(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    if(worker) worker->running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_set_overrun_callback(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    if(worker) {
        auto cb = invocation.arg32(1);
        worker->overrun_callback = cb.has_value() ? cb.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_set_pair_callback(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    if(worker) {
        auto cb = invocation.arg32(1);
        worker->pair_callback = cb.has_value() ? cb.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_set_context(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    if(worker) {
        auto ctx = invocation.arg32(1);
        worker->context = ctx.has_value() ? ctx.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::worker_set_filter(ApiInvocation& invocation) {
    auto worker = object_arg<WorkerState>(invocation);
    if(worker) {
        auto filter = invocation.arg32(1);
        worker->filter = static_cast<std::uint16_t>(filter.has_value() ? filter.value() : 30);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::blocks_add_bit(ApiInvocation& invocation) {
    // Firmware lib/subghz/blocks/decoder.h layout (verified):
    //   uint32_t parser_step     @0
    //   uint32_t te_last         @4
    //   uint64_t decode_data     @8   (8-aligned)
    //   uint8_t  decode_count_bit @16 (1 byte)
    // decoder.c semantics: shift the bit into decode_data, bump the byte
    // count. Reading decode_data at the struct start corrupts parser_step
    // and te_last on every writeback — the layout mistake this fixes.
    auto decoder_ptr = invocation.arg32(0);
    auto bit = invocation.arg32(1);
    if(decoder_ptr && decoder_ptr.value() != 0 && bit) {
        auto data_bytes = invocation.memory().read(GuestPtr{decoder_ptr.value()}, 17);
        if(data_bytes) {
            const auto& b = data_bytes.value();
            std::uint64_t decode_data = 0;
            for(int i = 0; i < 8; ++i) {
                decode_data |= static_cast<std::uint64_t>(b[8 + i]) << (8u * i);
            }
            decode_data = (decode_data << 1u) | (bit.value() & 1u);
            const std::uint32_t count = static_cast<std::uint32_t>(b[16]) + 1u;
            std::vector<std::byte> out(9, std::byte{0});
            for(int i = 0; i < 8; ++i) {
                out[i] = static_cast<std::byte>((decode_data >> (8u * i)) & 0xffu);
            }
            out[8] = static_cast<std::byte>(count & 0xffu);
            // decode_data bytes land at +8..+15, count byte at +16 — write
            // the contiguous tail in one go, parser_step/te_last untouched.
            (void)invocation.memory().write(GuestPtr{decoder_ptr.value() + 8}, out);
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> SubGhzService::blocks_reverse_key(ApiInvocation& invocation) {
    // uint64 arg arrives in r0:r1 per AAPCS; bit_count in r2.
    auto low = invocation.arg32(0);
    auto high = invocation.arg32(1);
    auto bit_count = invocation.arg32(2);
    std::uint64_t key = (low.has_value() ? low.value() : 0u) |
        (static_cast<std::uint64_t>(high.has_value() ? high.value() : 0u) << 32u);
    const std::uint32_t bits = bit_count.has_value() ? bit_count.value() : 0;
    std::uint64_t reversed = 0;
    for(std::uint32_t i = 0; i < bits && i < 64; ++i) {
        reversed = (reversed << 1u) | ((key >> i) & 1u);
    }
    invocation.set_result_u64(reversed);
    return Result<void>::success();
}

Result<void> SubGhzService::blocks_crc8(ApiInvocation& invocation) {
    auto message_ptr = invocation.arg32(0);
    auto size = invocation.arg32(1);
    auto polynomial = invocation.arg32(2);
    auto init = invocation.arg32(3);
    std::uint8_t remainder = static_cast<std::uint8_t>(init.has_value() ? init.value() : 0);
    if(message_ptr && message_ptr.value() != 0 && size) {
        auto bytes = invocation.memory().read(GuestPtr{message_ptr.value()}, size.value());
        if(bytes) {
            for(std::size_t byte = 0; byte < bytes.value().size(); ++byte) {
                remainder ^= static_cast<std::uint8_t>(bytes.value()[byte]);
                for(int bit = 0; bit < 8; ++bit) {
                    if(remainder & 0x80u) {
                        remainder = static_cast<std::uint8_t>((remainder << 1u) ^
                            (polynomial.has_value() ? polynomial.value() : 0));
                    } else {
                        remainder = static_cast<std::uint8_t>(remainder << 1u);
                    }
                }
            }
        }
    }
    invocation.set_result_u32(remainder);
    return Result<void>::success();
}

Result<void> SubGhzService::registry_count(ApiInvocation& invocation) {
    // Empty registry: no protocol decoders are materialized. Apps iterating
    // zero entries simply show empty protocol lists, which is the honest
    // empty-backend answer — no protocol decode ever happens on empty air.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
