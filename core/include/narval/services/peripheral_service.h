#pragma once

#include <array>
#include <cstdint>
#include <narval/api/api_dispatcher.h>
#include <narval/cpu/cpu_engine.h>
#include <narval/cpu/mmio_device.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/guest_work_queue.h>
#include <unordered_map>
#include <vector>

namespace narval {

// STM32WB55 peripheral model: a sparse register file behind two MMIO windows
// (peripheral space and the private peripheral bus), plus guest-facing
// furi_hal_* / LL_* api handlers that share the same register state. Raw MMIO
// access and LL function calls therefore observe one coherent device model.
class PeripheralService {
public:
    PeripheralService(HandleTable& handles, GuestHeap& heap, GuestWorkQueue& work_queue);

    // Fills imported-variable backing with firmware-shaped bus structs so
    // guests that deref them directly (CS pin pokes, reg pokes) keep working.
    Result<void> populate_variables(const struct LoadedFapImage& image, GuestMemory& memory);

    Result<void> register_handlers(ApiDispatcher& dispatcher);
    // Attaches the peripheral MMIO windows to the cpu engine.
    Result<void> attach(CpuEngine& engine);

    void advance_time(std::uint32_t time_ms);

    // GPIO input injection: writes the IDR bit for a pin, matching what the
    // hardware input path reports for the same port/pin.
    void set_input_pin(std::uint32_t port_base, std::uint16_t pin_mask, bool high);
    std::uint32_t gpio_read(GuestMemory& memory, std::uint32_t pin_address);
    void gpio_write(GuestMemory& memory, std::uint32_t pin_address, bool level);

    std::uint64_t mmio_read(std::uint64_t address, unsigned size);
    void mmio_write(std::uint64_t address, unsigned size, std::uint64_t value);

private:
    struct WindowDevice final : MmioDevice {
        PeripheralService* service = nullptr;
        std::uint64_t base = 0;
        std::uint64_t mmio_read(std::uint64_t offset, unsigned size) override {
            return service->mmio_read(base + offset, size);
        }
        void mmio_write(std::uint64_t offset, unsigned size, std::uint64_t value) override {
            service->mmio_write(base + offset, size, value);
        }
    };

    struct InterruptLine {
        std::uint32_t isr = 0;
        std::uint32_t context = 0;
        bool enabled = false;
    };

    struct TimerState {
        // Fractional prescaled ticks carried between advance_time calls.
        double accum_ticks = 0;
        std::uint32_t last_ms = 0;
    };

    std::uint32_t reg_read(std::uint32_t address);
    void reg_write(std::uint32_t address, std::uint32_t value, unsigned size);
    bool is_timer_base(std::uint32_t address) const;
    std::uint32_t timer_cnt(std::uint32_t base);
    void timer_update(std::uint32_t base);
    std::optional<std::uint32_t> interrupt_id_for_timer(std::uint32_t base) const;
    void fire_interrupt(std::uint32_t interrupt_id);
    GuestPtr guest_cstring(GuestMemory& memory, const char* text);

    using Handler = Result<void> (PeripheralService::*)(ApiInvocation&);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> return_one(ApiInvocation& invocation);
    Result<void> interrupt_set_isr(ApiInvocation& invocation);
    Result<void> interrupt_set_isr_ex(ApiInvocation& invocation);
    Result<void> interrupt_enable(ApiInvocation& invocation);
    Result<void> interrupt_disable(ApiInvocation& invocation);
    Result<void> interrupt_pending(ApiInvocation& invocation);
    Result<void> ll_tim_init(ApiInvocation& invocation);
    Result<void> ll_tim_oc_init(ApiInvocation& invocation);
    Result<void> power_get_info(ApiInvocation& invocation);
    Result<void> version_uid(ApiInvocation& invocation);
    Result<void> version_uid_size(ApiInvocation& invocation);
    Result<void> version_get_ble_mac(ApiInvocation& invocation);
    Result<void> ble_glue_get_c2_info(ApiInvocation& invocation);
    Result<void> version_get_device_name(ApiInvocation& invocation);
    Result<void> cortex_timer_is_expired(ApiInvocation& invocation);
    Result<void> cortex_timer_get(ApiInvocation& invocation);
    Result<void> cortex_instructions_per_microsecond(ApiInvocation& invocation);
    Result<void> serial_dma_rx(ApiInvocation& invocation);
    Result<void> cdc_receive(ApiInvocation& invocation);
    Result<void> hid_state(ApiInvocation& invocation);
    Result<void> nfc_wait_event(ApiInvocation& invocation);
    Result<void> region_get(ApiInvocation& invocation);
    Result<void> region_get_band(ApiInvocation& invocation);
    GuestPtr region_backing_{0};
    Result<void> adc_convert_to_voltage(ApiInvocation& invocation);
    Result<void> resources_ext_pin_number(ApiInvocation& invocation);
    Result<void> power_float_result(ApiInvocation& invocation);
    Result<void> generic_alloc(ApiInvocation& invocation);
    Result<void> generic_free(ApiInvocation& invocation);
    Result<void> default_subghz_frequency(ApiInvocation& invocation);
    Result<void> subghz_frequency_at(ApiInvocation& invocation);
    Result<void> subghz_preset_data(ApiInvocation& invocation);
    Result<void> subghz_preset_data_size(ApiInvocation& invocation);
    Result<void> subghz_preset_name(ApiInvocation& invocation);
    Result<void> subghz_preset_count(ApiInvocation& invocation);
    Result<void> subghz_frequency_count(ApiInvocation& invocation);

    // Opaque handle for subghz worker/setting/environment objects.
    struct OpaqueObject {
        std::uint32_t value = 0;
    };

    HandleTable* handles_;
    GuestHeap* heap_;
    GuestPtr version_uid_ptr_{0};
    GuestWorkQueue* work_queue_;
    std::uint32_t usbd_noop_thunk_ = 0;

    WindowDevice peripheral_window_;
    WindowDevice ppb_window_;
    std::unordered_map<std::uint32_t, std::uint32_t> regs_;
    std::uint32_t subghz_preset_ptr_ = 0;
    std::uint32_t subghz_preset_size_ = 0;
    std::array<InterruptLine, 26> interrupts_{};
    std::unordered_map<std::uint32_t, TimerState> timers_;
    std::unordered_map<std::uint32_t, GuestPtr> cached_strings_;
    std::uint32_t time_ms_ = 0;
    // Materialized BLE MAC block returned by furi_hal_version_get_ble_mac.
    GuestPtr ble_mac_ptr_{0};
    GuestPtr ble_c2_info_ptr_{0};
};

} // namespace narval
