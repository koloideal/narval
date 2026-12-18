// Nfc module — mechanical depth-aware split of the former
// monolithic nfc_service.cpp; class unchanged, behavior identical.
#include <narval/services/hardware/nfc_service.h>
#include <narval/services/kernel/furi_service.h>
#include <algorithm>
#include <bit>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "nfc_internal.h"

namespace narval {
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
            auto alloc = heap_->allocate(16, 4);
            if(!alloc) continue;
            scanner->protocols_backing = alloc.value();
        }
        // NfcProtocol entries are single bytes: the firmware builds with
        // -fshort-enums and applications iterate the array with ldrb
        // (cepas_reader computed its end pointer as base + num, not num*4 —
        // word-sized entries made iso14443-4a invisible behind the high
        // bytes of iso14443-3a's slot and the poller was never allocated).
        std::vector<std::byte> backing(card_.protocols.size(), std::byte{0});
        for(std::size_t i = 0; i < card_.protocols.size(); ++i) {
            backing[i] = static_cast<std::byte>(card_.protocols[i] & 0xff);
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

Result<void> NfcService::scanner_stop(ApiInvocation& invocation) {
    auto scanner = object_from<ScannerObject>(*handles_, invocation);
    if(scanner) scanner->running = false;
    invocation.set_result_u32(0);
    return Result<void>::success();
}

} // namespace narval
