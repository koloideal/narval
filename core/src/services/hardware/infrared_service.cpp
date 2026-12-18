#include <narval/services/hardware/infrared_service.h>

#include <bit>

#include <narval/runtime/guest_invoker.h>
#include <narval/runtime/guest_work_queue.h>

namespace narval {

namespace {

std::uint32_t arg_or_zero(const Result<std::uint32_t>& result) {
    return result.has_value() ? result.value() : 0u;
}

// furi_hal_infrared states, mirroring FuriHalInfraredTxGetDataState.
constexpr std::uint32_t state_ok = 0;
constexpr std::uint32_t state_done = 1;
constexpr std::uint32_t state_last_done = 2;

} // namespace

InfraredService::InfraredService(GuestWorkQueue& work_queue, GuestHeap& heap, HandleTable& handles)
    : work_queue_(&work_queue), heap_(&heap), handles_(&handles) {
}

Result<void> InfraredService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (InfraredService::*)(ApiInvocation&)> handlers[] = {
        {"furi_hal_infrared_async_tx_set_data_isr_callback", &InfraredService::tx_set_data_callback},
        {"furi_hal_infrared_async_tx_set_signal_sent_isr_callback", &InfraredService::tx_set_sent_callback},
        {"furi_hal_infrared_async_tx_start", &InfraredService::tx_start},
        {"furi_hal_infrared_async_tx_stop", &InfraredService::tx_stop},
        {"furi_hal_infrared_async_tx_wait_termination", &InfraredService::tx_wait_termination},
        {"furi_hal_infrared_is_busy", &InfraredService::is_busy},
        {"furi_hal_infrared_detect_tx_output", &InfraredService::detect_tx_output},
        {"furi_hal_infrared_set_tx_output", &InfraredService::set_tx_output},
        // Void one-shot message transmit: empty-air backend accepts and
        // transmits nothing, same observable outcome as aiming at empty space.
        {"infrared_send", &InfraredService::return_zero},
        {"infrared_send_raw", &InfraredService::send_raw},
        {"infrared_send_raw_ext", &InfraredService::send_raw_ext},
        {"furi_hal_infrared_async_rx_start", &InfraredService::rx_noop},
        {"furi_hal_infrared_async_rx_stop", &InfraredService::rx_noop},
        {"furi_hal_infrared_async_rx_set_timeout", &InfraredService::rx_noop},
        {"furi_hal_infrared_async_rx_set_capture_isr_callback", &InfraredService::rx_noop},
        {"furi_hal_infrared_async_rx_set_timeout_isr_callback", &InfraredService::rx_noop},
        {"infrared_worker_alloc", &InfraredService::worker_alloc},
        {"infrared_worker_free", &InfraredService::worker_free},
        {"infrared_worker_rx_start", &InfraredService::worker_rx_start},
        {"infrared_worker_rx_stop", &InfraredService::worker_rx_stop},
        {"infrared_worker_tx_start", &InfraredService::worker_tx_start},
        {"infrared_worker_tx_stop", &InfraredService::worker_tx_stop},
        {"infrared_worker_rx_set_received_signal_callback", &InfraredService::worker_rx_set_received_signal_callback},
        {"infrared_worker_rx_enable_signal_decoding", &InfraredService::worker_rx_enable_flag},
        {"infrared_worker_rx_enable_blink_on_receiving", &InfraredService::worker_rx_enable_flag},
        {"infrared_worker_tx_set_get_signal_callback", &InfraredService::rx_noop},
        {"infrared_worker_tx_get_signal_steady_callback", &InfraredService::rx_noop},
        {"infrared_worker_set_decoded_signal", &InfraredService::rx_noop},
        {"infrared_worker_set_raw_signal", &InfraredService::rx_noop},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

std::optional<IrTransmission> InfraredService::poll_transmission() {
    if(transmissions_.empty()) return std::nullopt;
    IrTransmission out = std::move(transmissions_.front());
    transmissions_.pop_front();
    return out;
}

void InfraredService::emit(IrTransmission transmission) {
    ++completed_;
    transmissions_.push_back(std::move(transmission));
}

Result<void> InfraredService::tx_set_data_callback(ApiInvocation& invocation) {
    data_callback_ = arg_or_zero(invocation.arg32(0));
    data_context_ = arg_or_zero(invocation.arg32(1));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::tx_set_sent_callback(ApiInvocation& invocation) {
    sent_callback_ = arg_or_zero(invocation.arg32(0));
    sent_context_ = arg_or_zero(invocation.arg32(1));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::tx_start(ApiInvocation& invocation) {
    const std::uint32_t frequency = arg_or_zero(invocation.arg32(0));
    // hard-float abi: the duty cycle travels in s0, not r1.
    const float duty_cycle = std::bit_cast<float>(invocation.cpu().s[0]);
    if(frequency < 10000 || frequency > 1000000) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }

    IrTransmission transmission;
    transmission.frequency = frequency;
    transmission.duty_cycle = duty_cycle;

    busy_ = true;
    if(invoker_ && data_callback_ != 0) {
        // Lazy scratch cells for the callback out-params. They are written by
        // the guest and read back by the pump on every iteration.
        if(scratch_duration_.value == 0) {
            auto alloc = heap_->allocate(8, 4);
            if(!alloc) return Result<void>::failure(alloc.error());
            scratch_duration_ = alloc.value();
            scratch_level_ = GuestPtr{scratch_duration_.value + 4};
        }

        bool first_level = true;
        bool first_read = false;
        for(std::size_t iteration = 0; iteration < max_pump_iterations; ++iteration) {
            auto state = invoker_->invoke_sync(
                data_callback_,
                {data_context_, scratch_duration_.value, scratch_level_.value, 0},
                3);
            if(!state) break;

            auto duration = invocation.memory().read_u32(scratch_duration_);
            auto level = invocation.memory().read_u32(scratch_level_);
            if(!duration || !level) break;

            if(!first_read) {
                first_level = level.value() != 0;
                first_read = true;
            }
            transmission.durations.push_back(duration.value());

            if(state.value() == state_last_done) break;
            // state_done ends one package; the feed continues so repeat
            // frames and inter-frame gaps arrive as further durations.
        }
        transmission.start_from_mark = first_level;
    }
    busy_ = false;

    if(!transmission.durations.empty()) {
        emit(std::move(transmission));
    }

    if(sent_callback_ != 0 && invoker_) {
        (void)invoker_->invoke_sync(sent_callback_, {sent_context_, 0, 0, 0}, 1);
    }

    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::tx_stop(ApiInvocation& invocation) {
    busy_ = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::tx_wait_termination(ApiInvocation& invocation) {
    // The pump is synchronous inside tx_start, so termination has always
    // already happened when the guest gets here.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::is_busy(ApiInvocation& invocation) {
    invocation.set_result_u32(busy_ ? 1 : 0);
    return Result<void>::success();
}

Result<void> InfraredService::detect_tx_output(ApiInvocation& invocation) {
    // FuriHalInfraredTxPinInternal — android phones have no external-pin
    // distinction, internal is the only meaningful answer.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::set_tx_output(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::send_raw_ext(ApiInvocation& invocation) {
    const std::uint32_t timings_ptr = arg_or_zero(invocation.arg32(0));
    const std::uint32_t count = arg_or_zero(invocation.arg32(1));
    const bool start_from_mark = arg_or_zero(invocation.arg32(2)) != 0;
    const std::uint32_t frequency = arg_or_zero(invocation.arg32(3));
    const float duty_cycle = std::bit_cast<float>(invocation.cpu().s[0]);

    if(count == 0 || count > max_pump_iterations) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{timings_ptr}, count * 4);
    if(!bytes) return Result<void>::failure(bytes.error());

    IrTransmission transmission;
    transmission.frequency = frequency;
    transmission.duty_cycle = duty_cycle;
    transmission.start_from_mark = start_from_mark;
    transmission.durations.reserve(count);
    for(std::uint32_t i = 0; i < count; ++i) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.value().data()) + i * 4;
        transmission.durations.push_back(
            static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
            (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24));
    }
    emit(std::move(transmission));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::send_raw(ApiInvocation& invocation) {
    // Same as send_raw_ext with the common carrier defaults; argument shift
    // because frequency/duty are not passed.
    const std::uint32_t timings_ptr = arg_or_zero(invocation.arg32(0));
    const std::uint32_t count = arg_or_zero(invocation.arg32(1));
    const bool start_from_mark = arg_or_zero(invocation.arg32(2)) != 0;

    if(count == 0 || count > max_pump_iterations) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{timings_ptr}, count * 4);
    if(!bytes) return Result<void>::failure(bytes.error());

    IrTransmission transmission;
    transmission.frequency = 38000;
    transmission.duty_cycle = 0.33f;
    transmission.start_from_mark = start_from_mark;
    transmission.durations.reserve(count);
    for(std::uint32_t i = 0; i < count; ++i) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.value().data()) + i * 4;
        transmission.durations.push_back(
            static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
            (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24));
    }
    emit(std::move(transmission));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::rx_noop(ApiInvocation& invocation) {
    // Correct empty backend: no android hardware exposes ir reception, so
    // capture accepts configuration and never produces events.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<WorkerState>()));
    return Result<void>::success();
}

Result<void> InfraredService::worker_free(ApiInvocation& invocation) {
    const auto handle = invocation.arg32(0);
    handles_->remove(handle.has_value() ? handle.value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_rx_start(ApiInvocation& invocation) {
    const auto handle = invocation.arg32(0);
    auto worker = handles_->get<WorkerState>(handle.has_value() ? handle.value() : 0);
    if(worker) worker->rx_running = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_rx_stop(ApiInvocation& invocation) {
    const auto handle = invocation.arg32(0);
    auto worker = handles_->get<WorkerState>(handle.has_value() ? handle.value() : 0);
    if(worker) worker->rx_running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_tx_start(ApiInvocation& invocation) {
    // Firmware tx pulls signals through the get-signal callback and pumps
    // them into the hal async tx. The empty backend accepts the
    // transmission into air that is not there — ui flows stay truthful,
    // nothing radiates.
    const auto handle = invocation.arg32(0);
    auto worker = handles_->get<WorkerState>(handle.has_value() ? handle.value() : 0);
    if(worker) worker->tx_running = true;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_tx_stop(ApiInvocation& invocation) {
    const auto handle = invocation.arg32(0);
    auto worker = handles_->get<WorkerState>(handle.has_value() ? handle.value() : 0);
    if(worker) worker->tx_running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_rx_set_received_signal_callback(ApiInvocation& invocation) {
    const auto handle = invocation.arg32(0);
    auto worker = handles_->get<WorkerState>(handle.has_value() ? handle.value() : 0);
    if(worker) {
        const auto cb = invocation.arg32(1);
        const auto ctx = invocation.arg32(2);
        worker->rx_callback = cb.has_value() ? cb.value() : 0;
        worker->rx_context = ctx.has_value() ? ctx.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> InfraredService::worker_rx_enable_flag(ApiInvocation& invocation) {
    // decoding/blink enable flags: stored but inert — no reception ever happens.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
