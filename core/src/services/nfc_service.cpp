#include <narval/services/nfc_service.h>
#include <narval/services/furi_service.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace narval {

namespace {

constexpr std::uint32_t nfc_protocol_invalid = 0xffffffffu;

template<typename T>
std::shared_ptr<T> object_from(HandleTable& handles, ApiInvocation& invocation) {
    return handles.get<T>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
}

} // namespace

NfcService::NfcService(HandleTable& handles, GuestHeap& heap, VirtualFilesystem& vfs, GuestWorkQueue& work_queue)
    : handles_(&handles), heap_(&heap), vfs_(&vfs), work_queue_(&work_queue) {
}

Result<void> NfcService::register_handlers(ApiDispatcher& dispatcher) {
    const std::pair<const char*, Result<void> (NfcService::*)(ApiInvocation&)> handlers[] = {
        {"nfc_alloc", &NfcService::nfc_alloc},
        {"nfc_free", &NfcService::nfc_free},
        {"nfc_reset", &NfcService::nop},
        // Raw radio configuration surface (lib/nfc/nfc.h): void setters with
        // no meaning without a radio — correct-empty-backend accepts them
        // silently. nfc_start stores the callback for a future raw bridge;
        // with no radio the callback never fires, which is the
        // hardware-faithful "no card in field" behavior.
        {"nfc_start", &NfcService::raw_start},
        {"nfc_stop", &NfcService::nop},
        {"nfc_config", &NfcService::nop},
        {"nfc_set_fdt_poll_fc", &NfcService::nop},
        {"nfc_set_fdt_poll_poll_us", &NfcService::nop},
        {"nfc_set_fdt_listen_fc", &NfcService::nop},
        {"nfc_set_guard_time_us", &NfcService::nop},
        {"nfc_set_mask_receive_time_fc", &NfcService::nop},
        {"nfc_get_noise_level", &NfcService::return_zero},
        {"nfc_get_rssi", &NfcService::return_zero},
        {"nfc_scanner_alloc", &NfcService::scanner_alloc},
        {"nfc_scanner_free", &NfcService::scanner_free},
        {"nfc_scanner_start", &NfcService::scanner_start},
        {"nfc_scanner_stop", &NfcService::scanner_stop},
        {"nfc_poller_alloc", &NfcService::poller_alloc},
        {"nfc_poller_free", &NfcService::poller_free},
        {"nfc_poller_start", &NfcService::poller_start},
        {"nfc_poller_start_ex", &NfcService::poller_start_ex},
        {"nfc_poller_stop", &NfcService::poller_stop},
        {"nfc_poller_detect", &NfcService::poller_detect},
        {"nfc_poller_get_protocol", &NfcService::poller_get_protocol},
        {"nfc_poller_get_data", &NfcService::poller_get_data},
        {"nfc_listener_alloc", &NfcService::listener_alloc},
        {"nfc_listener_free", &NfcService::listener_free},
        {"nfc_listener_start", &NfcService::listener_start},
        {"nfc_listener_stop", &NfcService::listener_stop},
        {"nfc_device_alloc", &NfcService::device_alloc},
        {"nfc_device_free", &NfcService::device_free},
        {"nfc_device_get_protocol", &NfcService::device_get_protocol},
        {"nfc_device_set_data", &NfcService::device_set_data},
        {"nfc_device_get_data", &NfcService::device_get_data},
        {"nfc_device_get_uid", &NfcService::device_get_uid},
        {"nfc_device_set_uid", &NfcService::device_set_uid},
        {"mf_ultralight_alloc", &NfcService::protocol_data_alloc},
        {"mf_ultralight_free", &NfcService::protocol_data_free},
        {"mf_classic_alloc", &NfcService::protocol_data_alloc},
        {"mf_classic_free", &NfcService::protocol_data_free},
        // iso14443-3a data lives in guest memory with the exact firmware
        // layout because applications read struct fields directly.
        {"iso14443_3a_alloc", &NfcService::iso3a_alloc},
        {"iso14443_3a_free", &NfcService::iso3a_free},
        {"iso14443_3a_get_uid", &NfcService::iso3a_get_uid},
        {"iso14443_3a_set_uid", &NfcService::iso3a_set_uid},
        {"iso14443_3a_get_sak", &NfcService::iso3a_get_sak},
        {"iso14443_3a_set_sak", &NfcService::iso3a_set_sak},
        {"iso14443_3a_get_atqa", &NfcService::iso3a_get_atqa},
        {"iso14443_3a_set_atqa", &NfcService::iso3a_set_atqa},
        {"iso14443_3a_supports_iso14443_4", &NfcService::iso3a_supports_iso4},
        {"iso14443_3a_poller_get_data", &NfcService::iso3a_poller_get_data},
        {"iso14443_3a_poller_activate", &NfcService::iso3a_poller_activate},
        {"iso14443_3a_poller_check_presence", &NfcService::iso3a_poller_check_presence},
        {"iso14443_3a_poller_halt", &NfcService::iso3a_poller_halt},
        // Frame-level tx is not bridged to android transceive yet; the honest
        // answer is the timeout error, never a fabricated success.
        {"iso14443_3a_poller_txrx", &NfcService::iso3a_poller_txrx},
        {"iso14443_3a_poller_send_standard_frame", &NfcService::iso3a_poller_txrx},
        {"iso14443_3a_poller_txrx_custom_parity", &NfcService::iso3a_poller_txrx},
        {"iso14443_4a_poller_send_block", &NfcService::iso4x_send_block_error},
        {"iso14443_4b_poller_send_block", &NfcService::iso4x_send_block_error},
        // Idle-field truth for the rest of the surface: detection never
        // succeeds without a card, tx is an error, low-level hal accepts.
        {"nfc_poller_check_presence", &NfcService::return_false},
        {"mf_classic_poller_sync_write_block", &NfcService::iso4x_send_block_error},
        {"mf_classic_get_total_sectors_num", &NfcService::return_zero},
        {"nfc_listener_tx", &NfcService::return_false},
        {"nfc_device_load", &NfcService::device_load},
        {"nfc_device_save", &NfcService::device_save_impl},
        {"nfc_device_get_protocol_name", &NfcService::device_get_protocol_name},
    };
    for(const auto& [name, method] : handlers) {
        auto registered = dispatcher.register_handler(name, [this, method](ApiInvocation& invocation) {
            return (this->*method)(invocation);
        });
        if(!registered) return registered;
    }
    return Result<void>::success();
}

Result<void> NfcService::nop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_false(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_zero(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_null_handle(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::return_invalid_protocol(ApiInvocation& invocation) {
    invocation.set_result_u32(nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::nfc_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NfcObject>()));
    return Result<void>::success();
}

Result<void> NfcService::nfc_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::raw_start(ApiInvocation& invocation) {
    auto handle = invocation.arg32(0);
    auto object = handle ? handles_->get<NfcObject>(handle.value()) : nullptr;
    if(object) {
        auto cb = invocation.arg32(1);
        auto cx = invocation.arg32(2);
        object->raw_callback = cb ? cb.value() : 0;
        object->raw_context = cx ? cx.value() : 0;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::scanner_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<ScannerObject>()));
    return Result<void>::success();
}

Result<void> NfcService::scanner_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::scanner_start(ApiInvocation& invocation) {
    auto scanner = object_from<ScannerObject>(*handles_, invocation);
    if(scanner) {
        scanner->callback = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
        scanner->context = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
        scanner->running = true;
        const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
        if(handle != 0) scanner_handles_.push_back(handle);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

void NfcService::notify_card_detected(
    const std::vector<std::uint32_t>& protocols,
    const std::vector<std::uint8_t>& uid,
    std::uint16_t atqa,
    std::uint8_t sak,
    const std::vector<std::uint8_t>& memory,
    const std::vector<std::uint8_t>& version,
    const std::vector<std::uint8_t>& signature) {
    // Only the field state is recorded here. Everything that touches guest
    // memory or the work queue happens on the runtime thread in pump(), so
    // the injecting thread never races guest execution internals.
    card_.present = true;
    card_.presentation_id += 1;
    card_.protocols = protocols;
    // Scanner report enrichment: applications ignore bare rf-layer entries
    // and wait for the high-level protocol their pollers understand, because
    // the firmware scanner runs protocol detection itself. The ultralight
    // poller chain is genuinely backed now — guest poller code drives the
    // txrx emulator — so a sak==0x00 (ultralight family per iso14443-4)
    // honestly earns the MfUltralight entry. Ordering matters: applications
    // pick the most specific protocol as the LAST array element. MfClassic
    // and iso14443-4a stay unreported on purpose: their chains are not
    // backed (auth walls, no send_block) and reporting them would be the
    // same lie of success the truthful-negatives rule forbids.
    constexpr std::uint32_t protocol_iso14443_3a = 0;
    constexpr std::uint32_t protocol_mf_ultralight = 6;
    constexpr std::uint32_t protocol_mf_classic = 7;
    const bool has_3a = std::find(card_.protocols.begin(), card_.protocols.end(), protocol_iso14443_3a) != card_.protocols.end();
    if(sak == 0x00 && has_3a &&
       std::find(card_.protocols.begin(), card_.protocols.end(), protocol_mf_ultralight) == card_.protocols.end()) {
        card_.protocols.push_back(protocol_mf_ultralight);
    }
    // Mifare Classic sak values: 0x08=1K, 0x18=4K, 0x09=mini, 0x10/0x11=plus.
    // The chain is backed through the live transceive bridge: crypto1 runs in
    // guest code exactly like on firmware, and auth frames forward to the
    // real card — the one thing a snapshot could never emulate. Classic
    // detection pollers probe keys interactively, so this report is only as
    // truthful as the bridge is present, which matches firmware behavior on
    // a missing card closely enough: reads simply fail honestly.
    if((sak == 0x08 || sak == 0x18 || sak == 0x09 || sak == 0x10 || sak == 0x11) && has_3a &&
       std::find(card_.protocols.begin(), card_.protocols.end(), protocol_mf_classic) == card_.protocols.end()) {
        card_.protocols.push_back(protocol_mf_classic);
    }
    card_.uid = uid;
    if(card_.uid.size() > 10) card_.uid.resize(10);
    card_.atqa = atqa;
    card_.sak = sak;
    card_.memory = memory;
    card_.version = version;
    card_.signature = signature;
}

void NfcService::notify_card_removed() {
    card_.present = false;
    card_.protocols.clear();
    card_.uid.clear();
    card_.atqa = 0;
    card_.sak = 0;
}

void NfcService::pump(GuestMemory& memory, std::uint32_t time_ms) {
    if(card_.present) {
        emit_scanner_detection(memory);
    }
    // Consume activation callback results first: the firmware poller state
    // machine is driven by what the application returns, so the emission
    // below must observe the outcome of the previous cycle before re-arming.
    for(std::uint32_t handle : poller_handles_) {
        auto poller = handles_->get<PollerObject>(handle);
        if(!poller) continue;
        if(poller->pending_result && poller->pending_result->done) {
            const std::uint32_t command = poller->pending_result->r0;
            if(std::getenv("NARVAL_TRACE_API") != nullptr) {
                std::fprintf(stderr, "[nfc] poller callback returned command=%u\n", command);
            }
            poller->pending_result.reset();
            poller->emission_pending = false;
            // NfcCommand: Continue=0 Reset=1 Stop=2 — stop ends the session,
            // reset drops back to idle and re-activation starts over, and
            // continue re-arms the next poll cycle after a guard interval.
            if(command == 2) {
                poller->running = false;
            } else if(command == 1) {
                poller->activated = false;
            }
            poller->cooldown_until_ms = time_ms + 100;
        }
    }
    if(!card_.present) return;
    for(std::uint32_t handle : poller_handles_) {
        auto poller = handles_->get<PollerObject>(handle);
        if(poller) maybe_emit_activation(*poller, memory, time_ms);
    }
}

void NfcService::emit_scanner_detection(GuestMemory& memory) {
    if(card_.protocols.empty() || work_queue_ == nullptr) return;
    // The firmware scanner scans continuously: every running scanner that has
    // not yet been told about this card presentation receives the event,
    // including scanners started after the card was already in the field.
    for(std::uint32_t handle : scanner_handles_) {
        auto scanner = handles_->get<ScannerObject>(handle);
        if(!scanner || !scanner->running || scanner->callback == 0) continue;
        if(scanner->reported_presentation == card_.presentation_id) continue;

        // The protocol array lives in the scanner's own heap backing: in
        // firmware it belongs to the scanner instance and stays valid across
        // the scan session, so applications may legitimately read it after
        // the callback returns. 16 protocol slots match NfcProtocolNum.
        if(scanner->protocols_backing.value == 0) {
            auto alloc = heap_->allocate(16 * 4, 4);
            if(!alloc) continue;
            scanner->protocols_backing = alloc.value();
        }
        std::vector<std::byte> backing(card_.protocols.size() * 4, std::byte{0});
        for(std::size_t i = 0; i < card_.protocols.size(); ++i) {
            const std::uint32_t p = card_.protocols[i];
            backing[i * 4 + 0] = static_cast<std::byte>(p & 0xff);
            backing[i * 4 + 1] = static_cast<std::byte>((p >> 8) & 0xff);
            backing[i * 4 + 2] = static_cast<std::byte>((p >> 16) & 0xff);
            backing[i * 4 + 3] = static_cast<std::byte>((p >> 24) & 0xff);
        }
        auto written = memory.write(
            scanner->protocols_backing, std::span<const std::byte>(backing.data(), backing.size()));
        if(!written) continue;
        scanner->reported_presentation = card_.presentation_id;

        GuestWorkItem item;
        item.function = GuestPtr{scanner->callback};
        // NfcScannerEvent passed by value: 12 bytes in r0-r2, context in r3.
        // type=Detected(0), num, ptr — the pointer references the scanner's
        // own backing, exactly where firmware keeps it.
        item.args = {
            0u, // NfcScannerEventTypeDetected
            static_cast<std::uint32_t>(card_.protocols.size()),
            scanner->protocols_backing.value,
            scanner->context,
        };
        item.arg_count = 4;
        item.debug_name = "nfc scanner detected";
        work_queue_->push(std::move(item));
    }
}

bool NfcService::write_activation_data(PollerObject& poller, GuestMemory& memory) {
    if(poller.data_block.value == 0) {
        auto alloc = heap_->allocate(32, 4);
        if(!alloc) return false;
        poller.data_block = alloc.value();
    }
    // Iso14443_3aData firmware layout, all byte members so no padding:
    // uid[10] @0, uid_len @10, atqa[2] @11, sak @13.
    std::vector<std::byte> block(32, std::byte{0});
    for(std::size_t i = 0; i < card_.uid.size() && i < 10; ++i) {
        block[i] = static_cast<std::byte>(card_.uid[i]);
    }
    block[10] = static_cast<std::byte>(card_.uid.size());
    block[11] = static_cast<std::byte>(card_.atqa & 0xff);
    block[12] = static_cast<std::byte>((card_.atqa >> 8) & 0xff);
    block[13] = static_cast<std::byte>(card_.sak);
    // Iso14443_3aPollerEvent at +16: type=Ready(1) @16, data pointer @20
    // referencing the error union at +24, which reads zero (ErrorNone).
    const std::uint32_t event_base = poller.data_block.value + 16;
    const std::uint32_t error_base = poller.data_block.value + 24;
    block[16] = std::byte{1}; // Iso14443_3aPollerEventTypeReady
    block[20] = static_cast<std::byte>(error_base & 0xff);
    block[21] = static_cast<std::byte>((error_base >> 8) & 0xff);
    block[22] = static_cast<std::byte>((error_base >> 16) & 0xff);
    block[23] = static_cast<std::byte>((error_base >> 24) & 0xff);
    (void)event_base;
    auto written = memory.write(poller.data_block, std::span<const std::byte>(block.data(), block.size()));
    return static_cast<bool>(written);
}

void NfcService::maybe_emit_activation(
    PollerObject& poller,
    GuestMemory& memory,
    std::uint32_t time_ms) {
    // Only plain iso14443-3a pollers activate in this slice; higher protocol
    // pollers (ultralight, classic, iso14443-4) stay silent until their
    // chained state machines are implemented — documented road map.
    if(poller.protocol != 0) return;
    if(!poller.running || poller.callback == 0) return;
    if(poller.emission_pending) return;
    if(time_ms < poller.cooldown_until_ms) return;
    if(card_.uid.empty()) return;
    if(!write_activation_data(poller, memory)) return;
    poller.activated = true;

    GuestWorkItem item;
    item.function = GuestPtr{poller.callback};
    if(poller.extended) {
        // Extended mode: NfcGenericEventEx by value in r0-r1 — the inner
        // poller instance and the protocol event pointer — context in r2.
        item.args = {
            poller.inner_handle,
            poller.data_block.value + 16,
            poller.context,
            0u,
        };
        item.arg_count = 3;
    } else {
        // Plain mode: NfcGenericEvent by value in r0-r2 — protocol, instance,
        // event_data — context in r3. The event struct and its error union
        // live inside the poller's stable guest block, so interior pointers
        // stay valid for as long as the application cares to read them.
        item.args = {
            0u, // NfcProtocolIso14443_3a
            poller.inner_handle,
            poller.data_block.value + 16,
            poller.context,
        };
        item.arg_count = 4;
    }
    item.result = std::make_shared<CallbackResult>();
    item.debug_name = "nfc poller ready";
    poller.pending_result = item.result;
    poller.emission_pending = true;
    if(work_queue_) work_queue_->push(std::move(item));
}

Result<void> NfcService::scanner_stop(ApiInvocation& invocation) {
    auto scanner = object_from<ScannerObject>(*handles_, invocation);
    if(scanner) scanner->running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_alloc(ApiInvocation& invocation) {
    auto poller = std::make_shared<PollerObject>();
    poller->protocol = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    // The inner protocol-instance handle is what events expose and what the
    // iso14443_3a_poller_* transaction surface takes — a distinct identity
    // from the outer poller handle, mirroring the firmware's two objects.
    poller->inner_handle = handles_->insert(poller);
    const std::uint32_t handle = handles_->insert(poller);
    if(handle != 0) poller_handles_.push_back(handle);
    invocation.set_result_u32(handle);
    return Result<void>::success();
}

Result<void> NfcService::poller_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_start(ApiInvocation& invocation) {
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(poller) {
        poller->callback = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
        poller->context = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
        poller->running = true;
        // A fresh session re-arms the activation cycle: if a card already
        // sits in the field the next pump emits, exactly like the firmware
        // poller whose first poll cycle succeeds immediately.
        poller->activated = false;
        poller->emission_pending = false;
        poller->pending_result.reset();
        poller->cooldown_until_ms = 0;
        poller->extended = false;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_start_ex(ApiInvocation& invocation) {
    auto result = poller_start(invocation);
    if(result) {
        auto poller = object_from<PollerObject>(*handles_, invocation);
        if(poller) poller->extended = true;
    }
    return result;
}

Result<void> NfcService::poller_stop(ApiInvocation& invocation) {
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(poller) poller->running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_detect(ApiInvocation& invocation) {
    // Firmware detection performs the protocol's activation procedure against
    // whatever is in the field. The truthful answer composes the bridge's
    // field state with protocol matching: the card must be present and the
    // scanner-visible rf layer must cover the poller's protocol.
    auto poller = object_from<PollerObject>(*handles_, invocation);
    bool detected = false;
    if(poller && card_.present) {
        for(std::uint32_t p : card_.protocols) {
            if(p == poller->protocol) {
                detected = true;
                break;
            }
        }
    }
    invocation.set_result_u32(detected ? 1 : 0);
    return Result<void>::success();
}

Result<void> NfcService::poller_get_protocol(ApiInvocation& invocation) {
    auto poller = object_from<PollerObject>(*handles_, invocation);
    invocation.set_result_u32(poller ? poller->protocol : nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::poller_get_data(ApiInvocation& invocation) {
    // For iso14443-3a pollers the data is the activation struct in guest
    // memory — applications read uid/atqa/sak straight out of it. Before the
    // first activation the block reads as zeros, matching a freshly
    // allocated firmware data struct.
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(!poller || poller->protocol != 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(poller->data_block.value == 0) {
        auto alloc = heap_->allocate(32, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        poller->data_block = alloc.value();
        const std::vector<std::byte> zeros(32, std::byte{0});
        auto written = invocation.memory().write(
            poller->data_block, std::span<const std::byte>(zeros.data(), zeros.size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(poller->data_block.value);
    return Result<void>::success();
}

Result<void> NfcService::listener_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<NfcObject>()));
    return Result<void>::success();
}

Result<void> NfcService::listener_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::listener_start(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::listener_stop(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<DeviceObject>()));
    return Result<void>::success();
}

Result<void> NfcService::device_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_protocol(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    invocation.set_result_u32(device ? device->protocol : nfc_protocol_invalid);
    return Result<void>::success();
}

Result<void> NfcService::device_set_data(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    if(device) {
        device->protocol = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : nfc_protocol_invalid;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_data(ApiInvocation& invocation) {
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::device_get_uid(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t len_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || device->uid_backing.value == 0) {
        if(len_out != 0) (void)invocation.memory().write_u32(GuestPtr{len_out}, 0);
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(len_out != 0) (void)invocation.memory().write_u32(GuestPtr{len_out}, device->uid_len);
    invocation.set_result_u32(device->uid_backing.value);
    return Result<void>::success();
}

Result<void> NfcService::device_set_uid(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    if(!device) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t uid_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t uid_len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(uid_ptr == 0 || uid_len == 0 || uid_len > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    if(device->uid_backing.value == 0) {
        auto alloc = heap_->allocate(16, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        device->uid_backing = alloc.value();
    }
    auto bytes = invocation.memory().read(GuestPtr{uid_ptr}, uid_len);
    if(!bytes) return Result<void>::failure(bytes.error());
    auto written = invocation.memory().write(device->uid_backing, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    device->uid_len = uid_len;
    invocation.set_result_u32(1);
    return Result<void>::success();
}

namespace {

// Protocol enum order matches nfc_protocol.h exactly; names match the
// protocol_name strings files are serialized with.
constexpr const char* protocol_names[] = {
    "ISO14443-3A", "ISO14443-3B", "ISO14443-4A", "ISO14443-4B",
    "ISO15693-3", "FeliCa", "NTAG/Ultralight", "Mifare Classic",
    "Mifare Plus", "Mifare DESFire", "SLIX", "ST25TB",
    "NTAG4xx", "Type4Tag",
};
constexpr std::size_t protocol_count = sizeof(protocol_names) / sizeof(protocol_names[0]);

std::int32_t protocol_by_name(const std::string& name) {
    for(std::size_t i = 0; i < protocol_count; ++i) {
        if(name == protocol_names[i]) return static_cast<std::int32_t>(i);
    }
    return -1;
}

} // namespace

Result<void> NfcService::device_get_protocol_name(ApiInvocation& invocation) {
    const std::uint32_t protocol = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xffffffffu;
    if(protocol >= protocol_count) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // backing cstring in guest memory, allocated once per protocol
    if(protocol_name_backings_[protocol].value == 0) {
        const std::string name = protocol_names[protocol];
        auto alloc = heap_->allocate(name.size() + 1, 1);
        if(!alloc) return Result<void>::failure(alloc.error());
        auto bytes = std::vector<std::byte>(name.size() + 1);
        for(std::size_t i = 0; i < name.size(); ++i) bytes[i] = static_cast<std::byte>(name[i]);
        bytes[name.size()] = std::byte{0};
        auto written = invocation.memory().write(alloc.value(), std::span<const std::byte>(bytes.data(), bytes.size()));
        if(!written) return Result<void>::failure(written.error());
        protocol_name_backings_[protocol] = alloc.value();
    }
    invocation.set_result_u32(protocol_name_backings_[protocol].value);
    return Result<void>::success();
}

Result<void> NfcService::device_load(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || path_ptr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    // read cstring path
    std::string path;
    for(std::uint32_t i = 0; i < 256; ++i) {
        auto byte = invocation.memory().read(GuestPtr{path_ptr + i}, 1);
        if(!byte || byte.value().empty() || byte.value()[0] == std::byte{0}) break;
        path.push_back(static_cast<char>(byte.value()[0]));
    }
    auto resolved = vfs_->resolve(path);
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::error_code error;
    if(!std::filesystem::exists(resolved.value(), error)) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::ifstream stream(resolved.value());
    if(!stream) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string content((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());

    // line-based flipper format: only type+uid are needed for the uid layer;
    // protocol-specific sections load into the opaque container later.
    std::string type_name;
    std::vector<std::uint8_t> uid;
    std::istringstream lines(content);
    std::string line;
    while(std::getline(lines, line)) {
        if(line.rfind("Device type:", 0) == 0) {
            type_name = line.substr(12);
            while(!type_name.empty() && (type_name.front() == ' ')) type_name.erase(type_name.begin());
            while(!type_name.empty() && (type_name.back() == '\r' || type_name.back() == ' ')) type_name.pop_back();
        } else if(line.rfind("UID:", 0) == 0) {
            std::istringstream hexpart(line.substr(4));
            std::string byte_text;
            while(hexpart >> byte_text) {
                uid.push_back(static_cast<std::uint8_t>(std::stoul(byte_text, nullptr, 16)));
            }
        }
    }
    const std::int32_t protocol = protocol_by_name(type_name);
    if(protocol < 0 || uid.empty() || uid.size() > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    device->protocol = static_cast<std::uint32_t>(protocol);
    if(device->uid_backing.value == 0) {
        auto alloc = heap_->allocate(16, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        device->uid_backing = alloc.value();
    }
    std::vector<std::byte> uid_bytes(uid.size());
    for(std::size_t i = 0; i < uid.size(); ++i) uid_bytes[i] = static_cast<std::byte>(uid[i]);
    auto written = invocation.memory().write(device->uid_backing, std::span<const std::byte>(uid_bytes.data(), uid_bytes.size()));
    if(!written) return Result<void>::failure(written.error());
    device->uid_len = static_cast<std::uint32_t>(uid.size());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::device_save_impl(ApiInvocation& invocation) {
    auto device = object_from<DeviceObject>(*handles_, invocation);
    const std::uint32_t path_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!device || device->protocol >= protocol_count || path_ptr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    std::string path;
    for(std::uint32_t i = 0; i < 256; ++i) {
        auto byte = invocation.memory().read(GuestPtr{path_ptr + i}, 1);
        if(!byte || byte.value().empty() || byte.value()[0] == std::byte{0}) break;
        path.push_back(static_cast<char>(byte.value()[0]));
    }
    auto resolved = vfs_->resolve(path);
    if(!resolved) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto uid_bytes = device->uid_backing.value != 0
        ? invocation.memory().read(device->uid_backing, device->uid_len)
        : narval::Result<std::vector<std::byte>>::failure(Error::make(ErrorCode::InvalidArgument, "no uid"));
    std::ostringstream content;
    content << "Filetype: Flipper NFC device\nVersion: 4\n";
    content << "Device type: " << protocol_names[device->protocol] << "\n";
    content << "UID:";
    if(uid_bytes) {
        for(std::size_t i = 0; i < device->uid_len && i < uid_bytes.value().size(); ++i) {
            char buffer[4];
            std::snprintf(buffer, sizeof(buffer), " %02X", static_cast<unsigned>(uid_bytes.value()[i]));
            content << buffer;
        }
    }
    content << "\n";
    std::ofstream stream(resolved.value());
    if(!stream) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    stream << content.str();
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::protocol_data_alloc(ApiInvocation& invocation) {
    // MfUltralight/MfClassic/etc are firmware-internal structs: member0 is the
    // iso14443-3a base-data pointer and apps reach in directly (esubghz_chat
    // reads it to zero session buffers). Hand out real guest memory: a fat
    // zeroed container whose first word points at a base-data block.
    auto container = heap_->allocate(2048, 4);
    auto base = heap_->allocate(64, 4);
    if(!container || !base) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t base_ptr = base.value().value;
    std::vector<std::byte> head{
        static_cast<std::byte>(base_ptr & 0xffu),
        static_cast<std::byte>((base_ptr >> 8u) & 0xffu),
        static_cast<std::byte>((base_ptr >> 16u) & 0xffu),
        static_cast<std::byte>((base_ptr >> 24u) & 0xffu)};
    (void)invocation.memory().write(container.value(), head);
    invocation.set_result_u32(container.value().value);
    return Result<void>::success();
}

Result<void> NfcService::protocol_data_free(ApiInvocation& invocation) {
    auto ptr = invocation.arg32(0);
    if(ptr && ptr.value() != 0) (void)heap_->free(GuestPtr{ptr.value()});
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ---- iso14443-3a live slice ---------------------------------------------
//
// Iso14443_3aData firmware layout (all byte members, no padding):
//   uid[10] @0, uid_len @10, atqa[2] @11, sak @13 — 14 bytes total.
// The struct is real guest memory because applications read fields directly
// rather than only through accessors.

namespace {

constexpr std::uint32_t iso3a_uid_len_offset = 10;
constexpr std::uint32_t iso3a_atqa_offset = 11;
constexpr std::uint32_t iso3a_sak_offset = 13;
constexpr std::uint32_t iso3a_struct_size = 16; // 14 used, aligned allocation

constexpr std::uint32_t iso3a_error_none = 0;
constexpr std::uint32_t iso3a_error_not_present = 1;
constexpr std::uint32_t iso3a_error_timeout = 7;

} // namespace

Result<void> NfcService::iso3a_alloc(ApiInvocation& invocation) {
    auto alloc = heap_->allocate(iso3a_struct_size, 4);
    if(!alloc) return Result<void>::failure(alloc.error());
    const std::vector<std::byte> zeros(iso3a_struct_size, std::byte{0});
    auto written = invocation.memory().write(
        alloc.value(), std::span<const std::byte>(zeros.data(), zeros.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(alloc.value().value);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_free(ApiInvocation& invocation) {
    // The guest heap is arena-like in this runtime; freeing is a no-op on the
    // memory itself. Firmware semantics only require the pointer to die.
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_get_uid(ApiInvocation& invocation) {
    // Firmware returns a direct pointer into the struct — uid sits at offset
    // zero, so the struct address itself is the uid pointer.
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t len_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto len_bytes = invocation.memory().read(GuestPtr{data + iso3a_uid_len_offset}, 1);
    if(!len_bytes) return Result<void>::failure(len_bytes.error());
    if(len_out != 0) {
        auto written = invocation.memory().write_u32(
            GuestPtr{len_out}, static_cast<std::uint32_t>(len_bytes.value()[0]));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(data);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_set_uid(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t uid_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t uid_len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(data == 0 || uid_ptr == 0 || uid_len == 0 || uid_len > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{uid_ptr}, uid_len);
    if(!bytes) return Result<void>::failure(bytes.error());
    auto written = invocation.memory().write(
        GuestPtr{data}, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    const std::byte len_byte[1] = {static_cast<std::byte>(uid_len)};
    written = invocation.memory().write(
        GuestPtr{data + iso3a_uid_len_offset}, std::span<const std::byte>(len_byte, 1));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_get_sak(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{data + iso3a_sak_offset}, 1);
    if(!bytes) return Result<void>::failure(bytes.error());
    invocation.set_result_u32(static_cast<std::uint32_t>(bytes.value()[0]));
    return Result<void>::success();
}

Result<void> NfcService::iso3a_set_sak(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t sak = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(data != 0) {
        const std::byte byte[1] = {static_cast<std::byte>(sak & 0xff)};
        auto written = invocation.memory().write(
            GuestPtr{data + iso3a_sak_offset}, std::span<const std::byte>(byte, 1));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_get_atqa(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(data == 0 || out == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{data + iso3a_atqa_offset}, 2);
    if(!bytes) return Result<void>::failure(bytes.error());
    auto written = invocation.memory().write(
        GuestPtr{out}, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_set_atqa(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t atqa_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(data != 0 && atqa_ptr != 0) {
        auto bytes = invocation.memory().read(GuestPtr{atqa_ptr}, 2);
        if(!bytes) return Result<void>::failure(bytes.error());
        auto written = invocation.memory().write(
            GuestPtr{data + iso3a_atqa_offset},
            std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_supports_iso4(ApiInvocation& invocation) {
    // Firmware: SAK bit 5 advertises iso14443-4 compliance.
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{data + iso3a_sak_offset}, 1);
    if(!bytes) return Result<void>::failure(bytes.error());
    invocation.set_result_u32((static_cast<std::uint32_t>(bytes.value()[0]) & 0x20u) != 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_poller_get_data(ApiInvocation& invocation) {
    // Takes the inner protocol-instance handle, unlike nfc_poller_get_data
    // which takes the outer poller — both resolve to the same object here.
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(!poller || poller->data_block.value == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    invocation.set_result_u32(poller->data_block.value);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_poller_activate(ApiInvocation& invocation) {
    // Manual activation inside the callback: the firmware runs the full
    // collision-resolution exchange against the card. With a bridged card in
    // the field the result is already known — write the activation data into
    // the caller's struct exactly as a successful exchange would.
    const std::uint32_t data_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!card_.present || card_.uid.empty() || data_out == 0) {
        invocation.set_result_u32(iso3a_error_not_present);
        return Result<void>::success();
    }
    std::vector<std::byte> block(iso3a_struct_size, std::byte{0});
    for(std::size_t i = 0; i < card_.uid.size() && i < 10; ++i) {
        block[i] = static_cast<std::byte>(card_.uid[i]);
    }
    block[iso3a_uid_len_offset] = static_cast<std::byte>(card_.uid.size());
    block[iso3a_atqa_offset] = static_cast<std::byte>(card_.atqa & 0xff);
    block[iso3a_atqa_offset + 1] = static_cast<std::byte>((card_.atqa >> 8) & 0xff);
    block[iso3a_sak_offset] = static_cast<std::byte>(card_.sak);
    auto written = invocation.memory().write(
        GuestPtr{data_out}, std::span<const std::byte>(block.data(), 14));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(iso3a_error_none);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_poller_tx_error(ApiInvocation& invocation) {
    // No transceive bridge yet: the truthful answer for a frame that can
    // never reach the card is the timeout error, not a fabricated success.
    invocation.set_result_u32(iso3a_error_timeout);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_poller_check_presence(ApiInvocation& invocation) {
    invocation.set_result_u32(
        card_.present && !card_.uid.empty() ? iso3a_error_none : iso3a_error_not_present);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_poller_halt(ApiInvocation& invocation) {
    invocation.set_result_u32(iso3a_error_none);
    return Result<void>::success();
}

Result<void> NfcService::iso4x_send_block_error(ApiInvocation& invocation) {
    // Iso14443_4a/b send_block return error enums where zero is success —
    // which is why this must never answer zero without a real transceive.
    // Timeout is the honest shape of "the block could not be exchanged".
    // MfClassicError shares the same None=0 shape, so this covers it too.
    invocation.set_result_u32(3); // timeout in both error enums
    return Result<void>::success();
}

namespace {

// CRC-16/ISO14443-A: reflected poly 0x8408, init 0x6363, no final xor.
// Cards validate it on incoming frames and pollers validate it on answers,
// so the emulator must append genuine checksums — zero padding would be
// rejected by the guest-side protocol state machines.
std::uint16_t crc16_iso14443a(const std::uint8_t* data, std::size_t size) {
    std::uint16_t crc = 0x6363;
    for(std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for(int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0 ? (crc >> 1u) ^ 0x8408u : crc >> 1u;
        }
    }
    return crc;
}

void append_with_crc(std::vector<std::uint8_t>& out, const std::uint8_t* data, std::size_t size) {
    for(std::size_t i = 0; i < size; ++i) out.push_back(data[i]);
    const std::uint16_t crc = crc16_iso14443a(data, size);
    out.push_back(static_cast<std::uint8_t>(crc & 0xffu));
    out.push_back(static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
}

} // namespace

void NfcService::set_transceive_bridge(TransceiveBridge bridge) {
    transceive_bridge_ = std::move(bridge);
}

Result<void> NfcService::iso3a_poller_txrx(ApiInvocation& invocation) {
    // Card-emulation transceive: the firmware poller state machines live in
    // guest code and drive everything through this one primitive, so
    // answering truthfully here unlocks the whole ultralight-family read
    // chain. Answers come from the card image the host bridge captured at
    // detection time; without a card the honest answer is a timeout.
    auto tx_handle = invocation.arg32(1);
    auto rx_handle = invocation.arg32(2);
    if(!tx_handle || !rx_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "txrx args"));
    }
    auto tx = handles_->get<FuriService::BitBufferObject>(tx_handle.value());
    auto rx = handles_->get<FuriService::BitBufferObject>(rx_handle.value());
    const bool trace_nfc = std::getenv("NARVAL_TRACE_NFC") != nullptr;
    if(!tx || !rx || tx->bytes.empty()) {
        invocation.set_result_u32(iso3a_error_timeout);
        return Result<void>::success();
    }
    if(!card_.present) {
        if(trace_nfc) std::fprintf(stderr, "[nfc] txrx cmd=%02x -> timeout (no card)\n", tx->bytes[0]);
        invocation.set_result_u32(iso3a_error_timeout);
        return Result<void>::success();
    }

    const std::uint8_t command = tx->bytes[0];
    const bool raw_entry = std::string(invocation.placement().name) != "iso14443_3a_poller_send_standard_frame";

    // Live bridge takes precedence whenever the host can talk to the real
    // card: interactive commands (crypto1 auth, writes) are dynamic by
    // nature and no snapshot can answer them. Timeouts coming back from the
    // bridge are the card's own truth — there is deliberately no fallback to
    // the detection-time image, because answering a command the live card
    // just refused would be fabrication.
    if(transceive_bridge_) {
        std::vector<std::uint8_t> wire = tx->bytes;
        if(raw_entry && wire.size() > 2) {
            // Raw callers append crc themselves; the host radio layer adds it
            // again on transmit, so the trailing crc bytes must not go twice.
            wire.resize(wire.size() - 2);
        }
        std::vector<std::uint8_t> live = transceive_bridge_(wire);
        if(live.empty()) {
            if(trace_nfc) {
                std::fprintf(stderr, "[nfc] txrx cmd=%02x txlen=%zu -> timeout (live)\n", command, tx->bytes.size());
            }
            invocation.set_result_u32(iso3a_error_timeout);
            return Result<void>::success();
        }
        rx->bytes = live;
        if(raw_entry) {
            const std::uint16_t crc = crc16_iso14443a(live.data(), live.size());
            rx->bytes.push_back(static_cast<std::uint8_t>(crc & 0xffu));
            rx->bytes.push_back(static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
        }
        if(trace_nfc) {
            std::fprintf(stderr, "[nfc] txrx cmd=%02x txlen=%zu -> rxlen=%zu (live)\n", command, tx->bytes.size(), rx->bytes.size());
        }
        invocation.set_result_u32(iso3a_error_none);
        return Result<void>::success();
    }

    std::vector<std::uint8_t> response;
    bool answered = false;
    if(command == 0x30u && tx->bytes.size() >= 2 && !card_.memory.empty()) {
        // Mifare Ultralight READ: 16 bytes covering pages N..N+3 with
        // wrap-around at the memory end, exactly like real silicon. CRC does
        // NOT go into the buffer: at the standard-frame level the radio
        // validates it and reports validity through the error code, so guest
        // protocol logic expects exactly 16 payload bytes and rejects longer
        // frames as protocol errors (mf_ultralight_poller_read_page).
        const std::size_t page_count = card_.memory.size() / 4u;
        const std::size_t start_page = tx->bytes[1] % page_count;
        for(std::size_t i = 0; i < 16; ++i) {
            const std::size_t page = (start_page + i / 4u) % page_count;
            response.push_back(card_.memory[page * 4u + i % 4u]);
        }
        answered = true;
    } else if(command == 0x60u && !card_.version.empty()) {
        // GET_VERSION: replay the bytes the silicon itself answered at
        // detection. Type inference from memory size would be guesswork —
        // the capture is the truth by construction.
        response = card_.version;
        answered = true;
    } else if(command == 0x3cu && !card_.signature.empty()) {
        // READ_SIGNATURE: same replay logic, 32 bytes of per-chip ECC data.
        response = card_.signature;
        answered = true;
    } else if(command == 0x50u) {
        // HALT: the card correct answer is silence.
        invocation.set_result_u32(iso3a_error_timeout);
        return Result<void>::success();
    }
    // Unsupported commands (GET_VERSION, WRITE, auth, ...) honestly time out
    // the way cards without those features do; pollers degrade gracefully.

    if(!answered) {
        if(trace_nfc) {
            std::fprintf(stderr, "[nfc] txrx cmd=%02x txlen=%zu -> timeout (unanswered)\n", command, tx->bytes.size());
        }
        invocation.set_result_u32(iso3a_error_timeout);
        return Result<void>::success();
    }
    rx->bytes = response;
    if(raw_entry) {
        const std::uint16_t crc = crc16_iso14443a(response.data(), response.size());
        rx->bytes.push_back(static_cast<std::uint8_t>(crc & 0xffu));
        rx->bytes.push_back(static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
    }
    if(trace_nfc) {
        std::fprintf(
            stderr, "[nfc] txrx cmd=%02x txlen=%zu -> rxlen=%zu (%s)\n",
            command, tx->bytes.size(), rx->bytes.size(), raw_entry ? "raw+crc" : "standard");
    }
    invocation.set_result_u32(iso3a_error_none);
    return Result<void>::success();
}

} // namespace narval
