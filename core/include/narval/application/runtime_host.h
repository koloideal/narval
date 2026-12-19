#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <narval/api/api_catalog.h>
#include <narval/services/hardware/bt_service.h>
#include <narval/services/hardware/infrared_service.h>
#include <narval/services/hardware/nfc_service.h>
#include <narval/services/system/notification_service.h>
#include <narval/api/api_dispatcher.h>
#include <narval/application/fap_image_loader.h>
#include <narval/domain/error.h>
#include <narval/domain/input_types.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/runtime/runtime_session.h>
#include <optional>
#include <span>

namespace narval {

class CpuEngine;
class FuriService;
class GuiService;
class InputHardwareService;
class LibcService;
class MonoFramebuffer;

struct RuntimeHostOptions {
    std::size_t work_items_per_pump = 8;
    std::uint64_t callback_instruction_budget = 50000;
    // Host backing root for the virtual storage namespaces; empty means
    // a per-session temporary directory.
    std::filesystem::path storage_root;
};

// Composition root for one running FAP instance: owns the CPU engine, guest
// memory, service implementations and the runtime session behind a small
// facade. Used by the CLI and the Android JNI bridge; knows nothing about
// either platform.
class RuntimeHost {
public:
    static Result<std::unique_ptr<RuntimeHost>> create(RuntimeHostOptions options = {});
    ~RuntimeHost();

    RuntimeHost(const RuntimeHost&) = delete;
    RuntimeHost& operator=(const RuntimeHost&) = delete;

    Result<void> load_fap(std::span<const std::byte> fap_bytes, FapLoadOptions load_options = {});
    Result<void> load_fap(std::span<const std::byte> fap_bytes, ApiResolutionMode mode);

    // One cooperative iteration: advance the main context, drain pending
    // guest callbacks, then schedule expired timers as new guest work.
    Result<RuntimeSliceResult> pump_once(std::uint64_t max_instructions);

    // Virtual time in milliseconds; expires timers whose deadlines passed.
    void advance_time(std::uint32_t milliseconds);
    std::uint32_t current_time_ms() const;

    Result<bool> inject_input(InputKey key, InputType type);

    const MonoFramebuffer& framebuffer() const;

    // Drains one pending vibration/sound effect produced by guest notification
    // sequences, for host adapters with real feedback hardware.
    std::optional<NotificationEffect> poll_notification_effect();
    // Current status led color driven by guest notification sequences.
    LedColor led_color() const;
    std::optional<IrTransmission> poll_ir_transmission();
    void notify_nfc_card(
        const std::vector<std::uint32_t>& protocols,
        const std::vector<std::uint8_t>& uid = {},
        std::uint16_t atqa = 0,
        std::uint8_t sak = 0,
        const std::vector<std::uint8_t>& memory = {},
        const std::vector<std::uint8_t>& version = {},
        const std::vector<std::uint8_t>& signature = {},
        const std::vector<std::uint8_t>& historical_bytes = {});
    void notify_nfc_card_removed();
    // Live frame forwarding for interactive card commands; see
    // NfcService::set_transceive_bridge for the contract.
    void set_nfc_transceive_bridge(NfcService::TransceiveBridge bridge);
    void set_nfc_iso_dep_bridge(NfcService::TransceiveBridge bridge);
    void set_nfc_mf_classic_bridge(NfcService::MfClassicBridge bridge);

    // Live ble peripheral bridge for the serial gatt profile; see
    // BtService::BleSerialBridge for the contract. The notify_* forwards
    // are binder-thread safe by design — they record field state only and
    // must never be funnelled through the pump mutex, because the pump can
    // itself block inside BleSerialBridge::send_indication waiting for the
    // confirmation these calls deliver.
    void set_ble_bridge(std::shared_ptr<BtService::BleSerialBridge> bridge);
    void ble_central_connected(std::uint16_t mtu);
    void ble_central_disconnected();
    void ble_mtu_changed(std::uint16_t mtu);
    void ble_serial_rx(const std::vector<std::uint8_t>& bytes);
    void ble_tx_confirmed();
    void ble_rpc_reset();

    bool loaded() const;
    bool finished() const;
    std::optional<std::uint32_t> return_value() const;

    void set_api_trace(bool enabled);

private:
    RuntimeHost() = default;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace narval
