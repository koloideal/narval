#pragma once

#include <cstdint>
#include <memory>
#include <functional>
#include <vector>
#include <narval/api/api_dispatcher.h>
#include <narval/domain/error.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/guest_memory.h>
#include <narval/memory/handle_table.h>
#include <narval/storage/virtual_filesystem.h>
#include <narval/runtime/guest_work_queue.h>

namespace narval {

// Nfc service: correct object model plus the first live slice — iso14443-3a
// activation driven by real cards the host bridge reports.
//
// Model per the hardware policy: a flipper whose field state mirrors what the
// android reader-mode bridge observes. Objects allocate as real handles so
// application lifecycles run without null dereferences. When no card is in
// the field the service is the correct empty backend: scanners scan and no
// event fires, detection answers false, transceive answers timeout.
//
// When the bridge reports a card, two firmware paths are synthesized:
// - scanners receive the Detected event exactly as the firmware scanner
//   thread produces it (event by value in r0-r2, protocol array backed in
//   guest memory through the work queue payload mechanism);
// - running iso14443-3a pollers perform activation: the card's uid/atqa/sak
//   is materialized into an Iso14443_3aData struct in guest memory with the
//   exact firmware layout, and the poller callback receives the Ready event
//   wrapped in NfcGenericEvent, with the NfcCommand return value captured and
//   honored (stop ends the session, continue re-arms the next poll cycle).
//
// Card-dependent state is applied on the runtime thread inside pump(), never
// from the injecting thread: the bridge notification only records the field
// state, and pump materializes guest memory and work items.
class NfcService {
public:
    NfcService(HandleTable& handles, GuestHeap& heap, VirtualFilesystem& vfs, GuestWorkQueue& work_queue);

    Result<void> register_handlers(ApiDispatcher& dispatcher);

    // Runtime pump hook: applies pending card state to guest memory, emits
    // activation events for running pollers and collects their callback
    // results. Must run on the runtime thread, hence here and not in the
    // bridge notification itself.
    void pump(GuestMemory& memory, std::uint32_t time_ms);

    // Host bridge entry points: a real card entered or left the field.
    void notify_card_detected(
        const std::vector<std::uint32_t>& protocols,
        const std::vector<std::uint8_t>& uid = {},
        std::uint16_t atqa = 0,
        std::uint8_t sak = 0,
        const std::vector<std::uint8_t>& memory = {},
        const std::vector<std::uint8_t>& version = {},
        const std::vector<std::uint8_t>& signature = {},
        const std::vector<std::uint8_t>& historical_bytes = {});
    void notify_card_removed();

    // Live transceive bridge: when the host platform can talk to the real
    // card in the field (android NfcA), interactive commands — crypto1 auth,
    // writes, anything dynamic — forward frame-by-frame instead of replaying
    // the detection-time image. Snapshot emulation is inherently incapable of
    // auth handshakes; the bridge is what makes mifare classic honest. The
    // callable takes the tx payload (without crc) and returns the card's
    // response payload, empty on timeout/tag-loss.
    using TransceiveBridge = std::function<std::vector<std::uint8_t>(const std::vector<std::uint8_t>&)>;
    void set_transceive_bridge(TransceiveBridge bridge);
    // IsoDep transceive bridge: iso14443-4 block exchange is semantically
    // APDU-level payload passthrough — the firmware send_block encodes
    // blocks internally and android's IsoDep does the same in the nfc
    // controller — so a single payload-in/payload-out channel covers it.
    // Empty response means timeout/tag-loss, exactly like the raw bridge.
    void set_iso_dep_bridge(TransceiveBridge bridge);

    // crypto1 cipher state — the firmware struct is technically public
    // ({odd, even} in crypto1.h) but applications treat it as opaque through
    // the function API, so the host-handle object model is the faithful
    // narval representation. Public like FuriService::BitBufferObject so
    // tests and sibling services can inspect/resolve state.
    struct Crypto1Object {
        std::uint32_t odd = 0;
        std::uint32_t even = 0;
    };

private:
    struct NfcObject {
        std::uint32_t protocol = 0xffffffffu;
        std::uint32_t raw_callback = 0;
        std::uint32_t raw_context = 0;
    };
    struct ScannerObject {
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        bool running = false;
        // Presentation counter of the last card this scanner was told about;
        // scanners started while a card already sits in the field still owe
        // a detection event, exactly like the continuously-scanning firmware.
        std::uint32_t reported_presentation = 0;
        // Protocol array backing: in firmware the array lives inside the
        // scanner instance and stays valid across the scan session, so a
        // per-scanner heap block backs it rather than transient stack memory.
        GuestPtr protocols_backing{0};
    };
    struct PollerObject {
        std::uint32_t protocol = 0;
        std::uint32_t callback = 0;
        std::uint32_t context = 0;
        bool running = false;
        // Extended mode changes the callback ABI: plain mode passes the
        // NfcGenericEvent by value in r0-r2 with context in r3, while ex mode
        // passes NfcGenericEventEx{poller, parent_event_data} in r0-r1 with
        // context in r2 — verified against nfc_poller.c tail callback.
        bool extended = false;
        // Protocol-instance handle exposed inside events: applications pass
        // it back into the iso14443_3a_poller_* transaction surface, exactly
        // like the firmware's inner poller pointer.
        std::uint32_t inner_handle = 0;
        // One stable 32-byte guest block per poller, subdivided by firmware
        // layout: Iso14443_3aData at +0 (14 bytes used), the poller event
        // struct at +16, the error union at +24. Stability matters because
        // the event carries interior pointers.
        GuestPtr data_block{0};
        bool activated = false;
        bool emission_pending = false;
        std::uint32_t cooldown_until_ms = 0;
        std::shared_ptr<CallbackResult> pending_result;
    };
    struct DeviceObject {
        std::uint32_t protocol = 0xffffffffu;
        // uid backing lives in the guest heap because nfc_device_get_uid
        // hands the application a direct memory pointer, not a copy.
        GuestPtr uid_backing{0};
        std::uint32_t uid_len = 0;
    };
    struct CardState {
        bool present = false;
        std::uint32_t presentation_id = 0;
        std::vector<std::uint32_t> protocols;
        std::vector<std::uint8_t> uid;
        std::uint16_t atqa = 0;
        std::uint8_t sak = 0;
        // Card memory read host-side at detection time (mifare ultralight
        // family pages, 4 bytes each). The txrx emulator answers poller
        // commands from this image; empty means unread/unsupported card.
        std::vector<std::uint8_t> memory;
        // One-shot command answers captured live at detection: GET_VERSION
        // (8 bytes) and READ_SIGNATURE (32 bytes). Capturing the silicon's
        // own answers beats inferring types from memory size — the emulator
        // replays exactly what the real card said; empty means the card
        // itself did not answer, which is also the truth.
        std::vector<std::uint8_t> version;
        std::vector<std::uint8_t> signature;
        // ATS historical bytes (T1..TK) as the card answered them, when
        // the host bridge exposes them (android IsoDep.historicalBytes).
        std::vector<std::uint8_t> historical_bytes;
    };

    TransceiveBridge transceive_bridge_;
    TransceiveBridge iso_dep_bridge_;

    Result<void> nop(ApiInvocation& invocation);
    Result<void> return_false(ApiInvocation& invocation);
    Result<void> return_zero(ApiInvocation& invocation);
    Result<void> return_null_handle(ApiInvocation& invocation);
    Result<void> return_invalid_protocol(ApiInvocation& invocation);

    Result<void> nfc_alloc(ApiInvocation& invocation);
    Result<void> nfc_free(ApiInvocation& invocation);
    Result<void> raw_start(ApiInvocation& invocation);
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
    // Mifare Classic pure-data surface: geometry helpers and data-model
    // accessors over the MfClassicData struct materialized in guest memory.
    // Nothing here touches hardware — these are the data-object operations
    // applications use to interpret already-loaded card images.
    Result<void> mf_classic_data_alloc(ApiInvocation& invocation);
    Result<void> mf_classic_data_free(ApiInvocation& invocation);
    Result<void> mfc_get_total_sectors_num(ApiInvocation& invocation);
    Result<void> mfc_get_total_block_num(ApiInvocation& invocation);
    Result<void> mfc_get_first_block_num_of_sector(ApiInvocation& invocation);
    Result<void> mfc_get_blocks_num_in_sector(ApiInvocation& invocation);
    Result<void> mfc_get_sector_trailer_num_by_sector(ApiInvocation& invocation);
    Result<void> mfc_get_sector_trailer_num_by_block(ApiInvocation& invocation);
    Result<void> mfc_is_sector_trailer(ApiInvocation& invocation);
    Result<void> mfc_get_sector_by_block(ApiInvocation& invocation);
    Result<void> mfc_is_key_found(ApiInvocation& invocation);
    Result<void> mfc_is_block_read(ApiInvocation& invocation);
    Result<void> mfc_set_block_read(ApiInvocation& invocation);
    Result<void> mfc_set_sector_trailer_read(ApiInvocation& invocation);
    Result<void> mfc_get_uid(ApiInvocation& invocation);
    Result<void> mfc_get_base_data(ApiInvocation& invocation);
    Result<void> mfc_get_sector_trailer_by_sector(ApiInvocation& invocation);
    Result<void> mfc_copy(ApiInvocation& invocation);
    // iso14443-3a live slice: data is a real struct in guest memory because
    // applications read its fields directly, so these accessors implement the
    // exact firmware semantics over that memory.
    Result<void> iso3a_alloc(ApiInvocation& invocation);
    Result<void> iso3a_free(ApiInvocation& invocation);
    Result<void> iso3a_get_uid(ApiInvocation& invocation);
    Result<void> iso3a_set_uid(ApiInvocation& invocation);
    Result<void> iso3a_get_sak(ApiInvocation& invocation);
    Result<void> iso3a_set_sak(ApiInvocation& invocation);
    Result<void> iso3a_get_atqa(ApiInvocation& invocation);
    Result<void> iso3a_set_atqa(ApiInvocation& invocation);
    Result<void> iso3a_supports_iso4(ApiInvocation& invocation);
    Result<void> iso3a_poller_get_data(ApiInvocation& invocation);
    Result<void> iso3a_poller_activate(ApiInvocation& invocation);
    Result<void> iso3a_poller_tx_error(ApiInvocation& invocation);
    Result<void> iso3a_poller_txrx(ApiInvocation& invocation);
    Result<void> iso3a_poller_check_presence(ApiInvocation& invocation);
    Result<void> iso3a_poller_halt(ApiInvocation& invocation);
    Result<void> iso4x_send_block_error(ApiInvocation& invocation);
    // iso14443-4a live slice: activation materializes the 4a data chain
    // (3a struct + 4a struct + ats) and send_block bridges to IsoDep.
    // Protocol tree accessors: static firmware table, apps walk it to pick
    // the most specific detected protocol — a wrong answer silently breaks
    // scanner-driven app flow (cepas_reader never allocated its poller).
    Result<void> protocol_get_parent(ApiInvocation& invocation);
    Result<void> protocol_has_parent(ApiInvocation& invocation);
    // mf_ultralight pure geometry: type-keyed tables and version inference,
    // exactly the firmware mf_ultralight_features table semantics.
    Result<void> mfu_get_pages_total(ApiInvocation& invocation);
    Result<void> mfu_get_config_page_num(ApiInvocation& invocation);
    Result<void> mfu_get_type_by_version(ApiInvocation& invocation);
    Result<void> iso4a_send_block(ApiInvocation& invocation);
    Result<void> iso4a_get_uid(ApiInvocation& invocation);
    Result<void> iso4a_set_uid(ApiInvocation& invocation);
    Result<void> iso4a_get_base_data(ApiInvocation& invocation);
    Result<void> iso4a_get_historical_bytes(ApiInvocation& invocation);
    // crypto1 (lib/nfc/helpers/crypto1.c): the mifare classic cipher as pure
    // host-side math over handle-based state objects and BitBuffer handles.
    // Bit-exact port — the guest poller's auth handshakes forward through
    // the live transceive bridge, so any deviation breaks real cards.
    Result<void> crypto1_alloc(ApiInvocation& invocation);
    Result<void> crypto1_free(ApiInvocation& invocation);
    Result<void> crypto1_reset(ApiInvocation& invocation);
    Result<void> crypto1_init(ApiInvocation& invocation);
    Result<void> crypto1_bit(ApiInvocation& invocation);
    Result<void> crypto1_byte(ApiInvocation& invocation);
    Result<void> crypto1_word(ApiInvocation& invocation);
    Result<void> crypto1_prng_successor(ApiInvocation& invocation);
    Result<void> crypto1_is_weak_prng_nonce(ApiInvocation& invocation);
    Result<void> crypto1_lfsr_rollback_word(ApiInvocation& invocation);
    Result<void> crypto1_nonce_matches_encrypted_parity_bits(ApiInvocation& invocation);
    Result<void> crypto1_decrypt_nt_enc(ApiInvocation& invocation);
    Result<void> crypto1_decrypt(ApiInvocation& invocation);
    Result<void> crypto1_encrypt(ApiInvocation& invocation);
    Result<void> crypto1_encrypt_reader_nonce(ApiInvocation& invocation);
    // Pure-math helper exports on the mifare classic auth path:
    // nfc_util parity helpers, iso14443 crc over BitBuffers, bit_lib
    // byte/number conversion — all imported directly by guest poller code.
    Result<void> nfc_util_even_parity8(ApiInvocation& invocation);
    Result<void> nfc_util_even_parity32(ApiInvocation& invocation);
    Result<void> nfc_util_odd_parity8(ApiInvocation& invocation);
    Result<void> nfc_util_odd_parity(ApiInvocation& invocation);
    Result<void> iso14443_crc_append(ApiInvocation& invocation);
    Result<void> iso14443_crc_check(ApiInvocation& invocation);
    Result<void> iso14443_crc_trim(ApiInvocation& invocation);
    Result<void> bit_lib_bytes_to_num_be(ApiInvocation& invocation);
    Result<void> bit_lib_bytes_to_num_le(ApiInvocation& invocation);
    Result<void> bit_lib_num_to_bytes_be(ApiInvocation& invocation);
    Result<void> bit_lib_num_to_bytes_le(ApiInvocation& invocation);

    void emit_scanner_detection(GuestMemory& memory);
    void maybe_emit_activation(
        PollerObject& poller,
        GuestMemory& memory,
        std::uint32_t time_ms);
    bool write_activation_data(PollerObject& poller, GuestMemory& memory);

    HandleTable* handles_;
    GuestHeap* heap_;
    VirtualFilesystem* vfs_;
    GuestPtr protocol_name_backings_[14] = {};
    GuestWorkQueue* work_queue_ = nullptr;
    std::vector<std::uint32_t> scanner_handles_;
    std::vector<std::uint32_t> poller_handles_;
    CardState card_;
};

} // namespace narval
