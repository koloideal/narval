#pragma once

#include <cstdint>
#include <memory>
#include <functional>
#include <vector>
#include <optional>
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

    // Mifare Classic operation bridge — deliberately NOT frame-level. The
    // crypto1 encrypted phase mixes encrypted parity bits into the wire
    // stream (firmware crypto1_encrypt_reader_nonce computes parity as
    // filter(odd) ^ odd_parity(plaintext)), and byte-oriented host radios
    // generate parity in hardware — so the frames physically cannot be
    // forwarded. What stock Android CAN do is the whole handshake inside
    // its own NFC stack: android.nfc.tech.MifareClassic exposes exactly
    // authenticate/read/write, and the controller handles the crypto. The
    // bridge therefore sits at operation level, the same shape IsoDep took
    // for iso14443-4. Empty optional means no classic session on this card.
    struct MfClassicBridge {
        std::function<bool(std::uint8_t sector, std::uint8_t key_type, const std::vector<std::uint8_t>& key6)> auth;
        std::function<std::vector<std::uint8_t>(std::uint8_t block)> read;   // 16 bytes, empty on failure
        std::function<bool(std::uint8_t block, const std::vector<std::uint8_t>& data16)> write;
    };
    void set_mf_classic_bridge(MfClassicBridge bridge);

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
        // MfUltralight chain (protocol 6): the poller owns a full
        // MfUltralightData struct plus its iso14443-3a base-data block and a
        // stable event block (event struct at +0, data union at +8), because
        // the firmware poller allocates all of them at alloc time and events
        // carry interior pointers. mfu_stage drives the host-side read state
        // machine across pump cycles: 0 idle, 1 RequestMode emitted and
        // awaiting the application's answer, 2 terminal read event emitted.
        GuestPtr mfu_data_block{0};
        GuestPtr mfu_base_block{0};
        GuestPtr mfu_event_block{0};
        std::uint32_t mfu_stage = 0;
        // Write-mode continuation state: the application's RequestMode
        // answer (0=read 1=write 2=dict-attack) captured when the read
        // completes, and the write_data pointer it answers RequestWriteData
        // with — the chain resumes past ReadSuccess only in write mode.
        std::uint32_t mfu_mode = 0;
        std::uint32_t mfu_write_result_event = 0;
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
    MfClassicBridge mfc_bridge_;
    bool mfc_bridge_set_ = false;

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
    // Mifare Classic sync operations: host-side compositions over the
    // operation bridge. detect_type derives from the card's own SAK — the
    // firmware probes interactively, but the sak is equally the card's
    // claim and standard practice everywhere high-level (android included).
    // auth/read/write map one-to-one onto the bridge; without a bridge —
    // or without a card — the honest answer is NotPresent.
    Result<void> mfc_sync_detect_type(ApiInvocation& invocation);
    Result<void> mfc_sync_auth(ApiInvocation& invocation);
    Result<void> mfc_sync_read_block(ApiInvocation& invocation);
    Result<void> mfc_sync_write_block(ApiInvocation& invocation);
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
    Result<void> iso3a_poller_sync_read(ApiInvocation& invocation);
    Result<void> iso3a_reset(ApiInvocation& invocation);
    Result<void> poller_trx(ApiInvocation& invocation);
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
    // mf_ultralight poller-level command operations: one frame exchange each
    // against the txrx backing, result payload written to the caller's
    // struct. Applications drive these inside their own poller callbacks,
    // exactly like the firmware's sync layer does internally.
    Result<void> mfu_poller_read_page(ApiInvocation& invocation);
    Result<void> mfu_poller_write_page(ApiInvocation& invocation);
    Result<void> mfu_poller_read_version(ApiInvocation& invocation);
    Result<void> mfu_poller_read_signature(ApiInvocation& invocation);
    Result<void> mfu_poller_read_counter(ApiInvocation& invocation);
    Result<void> mfu_poller_read_tearing_flag(ApiInvocation& invocation);
    // mf_ultralight sync api: in firmware a blocking composition over the
    // poller machinery; here the same read executed synchronously host-side.
    // Observable contract identical: data object filled, error code returned.
    Result<void> mfu_sync_read_card(ApiInvocation& invocation);
    Result<void> mfu_sync_read_page(ApiInvocation& invocation);
    Result<void> mfu_sync_read_version(ApiInvocation& invocation);
    Result<void> mfu_sync_read_signature(ApiInvocation& invocation);
    Result<void> mfu_sync_read_counter(ApiInvocation& invocation);
    Result<void> mfu_sync_read_tearing_flag(ApiInvocation& invocation);
    Result<void> mfu_sync_write_page(ApiInvocation& invocation);
    // mf_ultralight pure-data helpers over the materialized struct.
    Result<void> mfu_copy(ApiInvocation& invocation);
    Result<void> mfu_reset(ApiInvocation& invocation);
    Result<void> mfu_get_base_data(ApiInvocation& invocation);
    Result<void> mfu_get_uid(ApiInvocation& invocation);
    Result<void> mfu_set_uid(ApiInvocation& invocation);
    Result<void> mfu_is_all_data_read(ApiInvocation& invocation);
    Result<void> mfu_get_feature_support_set(ApiInvocation& invocation);
    Result<void> mfu_support_feature(ApiInvocation& invocation);
    Result<void> mfu_get_config_page(ApiInvocation& invocation);
    Result<void> mfu_detect_protocol(ApiInvocation& invocation);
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

    // One ultralight-family frame exchange against whatever backing is
    // truthful right now: the live bridge when a real card session is open,
    // otherwise the detection-time snapshot emulator. nullopt is the honest
    // timeout — no card, unanswered command, tag loss. Shared by the iso3a
    // txrx API surface and the host-side ultralight read engine.
    std::optional<std::vector<std::uint8_t>> txrx_exchange(const std::vector<std::uint8_t>& frame);

    // Host-side replication of the firmware ultralight read path
    // (mf_ultralight_poller read mode): version, type inference, signature,
    // sequential page reads, best-effort counters/tearing flags, and the
    // default-password attempt shape — all through txrx_exchange, so the
    // snapshot and the live bridge produce identical structure.
    struct MfuCardRead {
        std::uint32_t error = 0;  // MfUltralightError
        std::uint32_t type = 0;
        std::uint32_t feature_set = 0;
        std::uint8_t version[8] = {};
        bool version_valid = false;
        std::uint8_t signature[32] = {};
        bool signature_valid = false;
        std::vector<std::uint8_t> pages;  // flat, 4 bytes per page, pages_total entries
        std::uint32_t counters[3] = {0, 0, 0};
        bool counters_valid = false;
        std::uint16_t pages_read = 0;
        std::uint16_t pages_total = 0;
    };
    MfuCardRead host_read_ultralight();
    // Allocates and wires the ultralight chain blocks of a protocol-6
    // poller on first use: the 2112-byte data struct with its base pointer
    // at @0, the 64-byte iso3a base block, the 32-byte event block. Shared
    // by activation and nfc_poller_get_data.
    bool ensure_mfu_blocks(PollerObject& poller, GuestMemory& memory);
    // Protocol-6 activation: emits the RequestMode event with the union
    // pre-filled to Read, exactly like the firmware idle/request-mode
    // states. The read itself runs when the application's answer arrives.
    void maybe_emit_mfu_activation(
        PollerObject& poller,
        GuestMemory& memory,
        std::uint32_t time_ms);
    // Runs when a protocol-6 callback answer arrives: after RequestMode the
    // host read executes synchronously and the terminal ReadSuccess/
    // ReadFailed event is emitted; after the terminal event the chain
    // returns to idle so the next poll cycle re-activates, exactly like the
    // firmware state machine falling back to its idle state.
    void advance_mfu_chain(PollerObject& poller, GuestMemory& memory);
    std::uint32_t run_mfu_write_chain(
        GuestMemory& memory, std::uint32_t write_data_ptr, bool& wrote, std::uint32_t& error_out);
    // Writes a read result into an MfUltralightData struct in guest memory,
    // preserving the struct's own base-data pointer and filling that base
    // block with the card's uid/atqa/sak. Shared by the async poller chain
    // (poller-owned block) and the sync api (caller-provided object).
    bool write_mfu_data(GuestMemory& memory, std::uint32_t data_ptr, const MfuCardRead& read);
    // Single command primitives shared by the poller-level and sync-level
    // read operations: execute one txrx and copy the payload into guest
    // memory. Return the MfUltralightError the firmware primitive would.
    std::uint32_t mfu_host_read_pages(std::uint32_t start_page, std::uint8_t* out16);
    std::uint32_t mfu_host_version(std::uint8_t* out8);
    std::uint32_t mfu_host_signature(std::uint8_t* out32);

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
