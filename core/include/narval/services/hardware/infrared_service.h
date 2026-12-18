#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>

namespace narval {

class GuestInvoker;
class GuestWorkQueue;
class HandleTable;

// One finished infrared transmission drained by the host backend: carrier
// parameters plus the alternating duration stream in microseconds, with the
// level of the first duration (true = mark / LED on).
struct IrTransmission {
    std::uint32_t frequency = 38000;
    float duty_cycle = 0.33f;
    bool start_from_mark = true;
    std::vector<std::uint32_t> durations;
};

// High-level implementation of the infrared transmit path. The design center
// is the furi_hal async tx interface: every transmit-capable app funnels
// there eventually, including ones that statically link lib/infrared — the
// encoder runs guest-side and feeds the hal one (duration, level) pair per
// callback invocation. The pump below invokes that callback synchronously
// and assembles the finished stream, which is what android's
// ConsumerIrManager.transmit expects almost verbatim.
//
// Receive is a correct empty backend by policy: rx functions accept and
// never fire, because no android hardware exposes ir reception.
class InfraredService {
public:
    InfraredService(GuestWorkQueue& work_queue, GuestHeap& heap, HandleTable& handles);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    void set_guest_invoker(GuestInvoker* invoker) { invoker_ = invoker; }

    // Host backend drain point, mirroring the notification effect queue.
    std::optional<IrTransmission> poll_transmission();
    // Test/verification hook: transmissions completed so far.
    std::size_t transmissions_completed() const { return completed_; }

private:
    // Empty-backend worker object: lifecycle is real, received-signal
    // callbacks simply never fire because no ir receiver exists.
    struct WorkerState {
        bool rx_running = false;
        bool tx_running = false;
        std::uint32_t rx_callback = 0;
        std::uint32_t rx_context = 0;
        bool decode_enabled = false;
        bool blink_enabled = false;
    };

    Result<void> worker_alloc(ApiInvocation& invocation);
    Result<void> worker_free(ApiInvocation& invocation);
    Result<void> worker_rx_start(ApiInvocation& invocation);
    Result<void> worker_rx_stop(ApiInvocation& invocation);
    Result<void> worker_tx_start(ApiInvocation& invocation);
    Result<void> worker_tx_stop(ApiInvocation& invocation);
    Result<void> worker_rx_set_received_signal_callback(ApiInvocation& invocation);
    Result<void> worker_rx_enable_flag(ApiInvocation& invocation);

    Result<void> tx_set_data_callback(ApiInvocation& invocation);
    Result<void> tx_set_sent_callback(ApiInvocation& invocation);
    Result<void> tx_start(ApiInvocation& invocation);
    Result<void> tx_stop(ApiInvocation& invocation);
    Result<void> tx_wait_termination(ApiInvocation& invocation);
    Result<void> is_busy(ApiInvocation& invocation);
    Result<void> detect_tx_output(ApiInvocation& invocation);
    Result<void> set_tx_output(ApiInvocation& invocation);
    Result<void> send_raw(ApiInvocation& invocation);
    Result<void> send_raw_ext(ApiInvocation& invocation);
    Result<void> rx_noop(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);

    void emit(IrTransmission transmission);

    GuestWorkQueue* work_queue_ = nullptr;
    GuestHeap* heap_ = nullptr;
    HandleTable* handles_ = nullptr;
    GuestPtr scratch_duration_{0};
    GuestPtr scratch_level_{0};
    GuestInvoker* invoker_ = nullptr;

    std::uint32_t data_callback_ = 0;
    std::uint32_t data_context_ = 0;
    std::uint32_t sent_callback_ = 0;
    std::uint32_t sent_context_ = 0;
    bool busy_ = false;

    std::deque<IrTransmission> transmissions_;
    std::size_t completed_ = 0;

    // Signals longer than this are malformed or adversarial; even hvac
    // frames with full state payloads stay under a few hundred edges.
    static constexpr std::size_t max_pump_iterations = 10000;
};

} // namespace narval
