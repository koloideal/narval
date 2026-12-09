#pragma once

#include <cstdint>
#include <memory>
#include <vector>
#include <vector>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/storage/virtual_filesystem.h>
#include <narval/runtime/guest_work_queue.h>

namespace narval {

// Correct empty backend for the nfc object model, per the hardware policy:
// semantically this is a flipper with no card in the field, forever. Objects
// allocate as real handles so application lifecycles run without null
// dereferences; scanners scan, pollers poll, listeners listen — and no event
// ever fires because no card ever appears. When an android reader-mode
// bridge lands, it plugs in behind the same objects rather than replacing
// their semantics.
//
// The device-data layer (nfc_device_* file load/save, protocol containers)
// is host-implementable without any rf and is the documented next slice;
// until then protocol data objects exist as opaque empty containers.
class NfcService {
public:
    NfcService(HandleTable& handles, GuestHeap& heap, VirtualFilesystem& vfs, GuestWorkQueue& work_queue);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

    // Host bridge entry point: a real card entered the field (android reader
    // mode). Synthesizes the firmware scanner detection path — running
    // scanners receive a Detected event through the guest work queue with
    // the protocol array backed in guest memory, exactly what the firmware
    // scanner thread produces when rf hardware sees a card.
    void notify_card_detected(
        const std::vector<std::uint32_t>& protocols,
        const std::vector<std::uint8_t>& uid = {},
        std::uint16_t atqa = 0,
        std::uint8_t sak = 0);
    void notify_card_removed();

private:
    struct NfcObject {
        std::uint32_t protocol = 0xffffffffu;
    };
    struct ScannerObject {
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        bool running = false;
    };
    struct PollerObject {
        std::uint32_t protocol = 0;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        bool running = false;
    };
    struct DeviceObject {
        std::uint32_t protocol = 0xffffffffu;
        // uid backing lives in the guest heap because nfc_device_get_uid
        // hands the application a direct memory pointer, not a copy.
        GuestPtr uid_backing{0};
        std::uint32_t uid_len = 0;
    };

    Result<void> nop(ApiInvocation& invocation);
    Result<void> return_false(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> return_null_handle(ApiInvocation& invocation);
    Result<void> return_invalid_protocol(ApiInvocation& invocation);

    Result<void> nfc_alloc(ApiInvocation& invocation);
    Result<void> nfc_free(ApiInvocation& invocation);
    Result<void> scanner_alloc(ApiInvocation& invocation);
    Result<void> scanner_free(ApiInvocation& invocation);
    Result<void> scanner_start(ApiInvocation& invocation);
    Result<void> scanner_stop(ApiInvocation& invocation);
    Result<void> poller_alloc(ApiInvocation& invocation);
    Result<void> poller_free(ApiInvocation& invocation);
    Result<void> poller_start(ApiInvocation& invocation);
    Result<void> poller_start_ex(ApiInvocation& invocation);
    Result<void> poller_stop(ApiInvocation& invocation);
    Result<void> poller_detect(ApiInvocation& invocation);
    Result<void> poller_get_protocol(ApiInvocation& invocation);
    Result<void> poller_get_data(ApiInvocation& invocation);
    Result<void> listener_alloc(ApiInvocation& invocation);
    Result<void> listener_free(ApiInvocation& invocation);
    Result<void> listener_start(ApiInvocation& invocation);
    Result<void> listener_stop(ApiInvocation& invocation);
    Result<void> device_alloc(ApiInvocation& invocation);
    Result<void> device_free(ApiInvocation& invocation);
    Result<void> device_get_protocol(ApiInvocation& invocation);
    Result<void> device_set_data(ApiInvocation& invocation);
    Result<void> device_get_data(ApiInvocation& invocation);
    Result<void> device_get_uid(ApiInvocation& invocation);
    Result<void> device_set_uid(ApiInvocation& invocation);
    Result<void> device_get_protocol_name(ApiInvocation& invocation);
    Result<void> device_load(ApiInvocation& invocation);
    Result<void> device_save_impl(ApiInvocation& invocation);
    Result<void> protocol_data_alloc(ApiInvocation& invocation);
    Result<void> protocol_data_free(ApiInvocation& invocation);

    HandleTable* handles_;
    GuestHeap* heap_;
    VirtualFilesystem* vfs_;
    GuestPtr protocol_name_backings_[14] = {};
    GuestWorkQueue* work_queue_ = nullptr;
    std::vector<std::uint32_t> scanner_handles_;
    bool card_present_ = false;
    std::vector<std::uint8_t> card_uid_;
};

} // namespace narval
