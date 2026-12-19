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
        {"mf_ultralight_get_pages_total", &NfcService::mfu_get_pages_total},
        {"mf_ultralight_get_config_page_num", &NfcService::mfu_get_config_page_num},
        {"mf_ultralight_get_type_by_version", &NfcService::mfu_get_type_by_version},
        {"mf_ultralight_free", &NfcService::protocol_data_free},
        // mf_ultralight poller chain: the sync api applications block on,
        // the poller-level command operations custom callbacks drive, and
        // the pure-data helpers over the materialized struct.
        {"mf_ultralight_poller_sync_read_card", &NfcService::mfu_sync_read_card},
        {"mf_ultralight_poller_sync_read_page", &NfcService::mfu_sync_read_page},
        {"mf_ultralight_poller_sync_read_version", &NfcService::mfu_sync_read_version},
        {"mf_ultralight_poller_sync_read_signature", &NfcService::mfu_sync_read_signature},
        {"mf_ultralight_poller_sync_read_counter", &NfcService::mfu_sync_read_counter},
        {"mf_ultralight_poller_sync_read_tearing_flag", &NfcService::mfu_sync_read_tearing_flag},
        {"mf_ultralight_poller_sync_write_page", &NfcService::mfu_sync_write_page},
        {"mf_ultralight_poller_read_page", &NfcService::mfu_poller_read_page},
        {"mf_ultralight_poller_read_page_from_sector", &NfcService::mfu_poller_read_page},
        {"mf_ultralight_poller_write_page", &NfcService::mfu_poller_write_page},
        {"mf_ultralight_poller_read_version", &NfcService::mfu_poller_read_version},
        {"mf_ultralight_poller_read_signature", &NfcService::mfu_poller_read_signature},
        {"mf_ultralight_poller_read_counter", &NfcService::mfu_poller_read_counter},
        {"mf_ultralight_poller_read_tearing_flag", &NfcService::mfu_poller_read_tearing_flag},
        {"mf_ultralight_copy", &NfcService::mfu_copy},
        {"mf_ultralight_reset", &NfcService::mfu_reset},
        {"mf_ultralight_get_base_data", &NfcService::mfu_get_base_data},
        {"mf_ultralight_get_uid", &NfcService::mfu_get_uid},
        {"mf_ultralight_set_uid", &NfcService::mfu_set_uid},
        {"mf_ultralight_is_all_data_read", &NfcService::mfu_is_all_data_read},
        {"mf_ultralight_get_feature_support_set", &NfcService::mfu_get_feature_support_set},
        {"mf_ultralight_support_feature", &NfcService::mfu_support_feature},
        {"mf_ultralight_get_config_page", &NfcService::mfu_get_config_page},
        {"mf_ultralight_detect_protocol", &NfcService::mfu_detect_protocol},
        {"mf_classic_alloc", &NfcService::mf_classic_data_alloc},
        {"mf_classic_free", &NfcService::mf_classic_data_free},
        // Mifare Classic pure-data surface: geometry and data-model helpers
        // over the guest-memory MfClassicData struct. No hardware involved —
        // poller sync operations stay honest-error elsewhere by design.
        {"mf_classic_get_total_sectors_num", &NfcService::mfc_get_total_sectors_num},
        {"mf_classic_get_total_block_num", &NfcService::mfc_get_total_block_num},
        {"mf_classic_get_first_block_num_of_sector", &NfcService::mfc_get_first_block_num_of_sector},
        {"mf_classic_get_blocks_num_in_sector", &NfcService::mfc_get_blocks_num_in_sector},
        {"mf_classic_get_sector_trailer_num_by_sector", &NfcService::mfc_get_sector_trailer_num_by_sector},
        {"mf_classic_get_sector_trailer_num_by_block", &NfcService::mfc_get_sector_trailer_num_by_block},
        {"mf_classic_is_sector_trailer", &NfcService::mfc_is_sector_trailer},
        {"mf_classic_get_sector_by_block", &NfcService::mfc_get_sector_by_block},
        {"mf_classic_is_key_found", &NfcService::mfc_is_key_found},
        {"mf_classic_is_block_read", &NfcService::mfc_is_block_read},
        {"mf_classic_set_block_read", &NfcService::mfc_set_block_read},
        {"mf_classic_set_sector_trailer_read", &NfcService::mfc_set_sector_trailer_read},
        {"mf_classic_get_uid", &NfcService::mfc_get_uid},
        {"mf_classic_get_base_data", &NfcService::mfc_get_base_data},
        {"mf_classic_get_sector_trailer_by_sector", &NfcService::mfc_get_sector_trailer_by_sector},
        {"mf_classic_copy", &NfcService::mfc_copy},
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
        {"iso14443_3a_poller_sync_read", &NfcService::iso3a_poller_sync_read},
        {"iso14443_3a_reset", &NfcService::iso3a_reset},
        {"nfc_poller_trx", &NfcService::poller_trx},
        // Frame-level tx is not bridged to android transceive yet; the honest
        // answer is the timeout error, never a fabricated success.
        {"iso14443_3a_poller_txrx", &NfcService::iso3a_poller_txrx},
        {"iso14443_3a_poller_send_standard_frame", &NfcService::iso3a_poller_txrx},
        {"iso14443_3a_poller_txrx_custom_parity", &NfcService::iso3a_poller_txrx},
        {"iso14443_4a_poller_send_block", &NfcService::iso4a_send_block},
        {"iso14443_4a_poller_send_chain_block", &NfcService::iso4a_send_block},
        {"iso14443_4b_poller_send_block", &NfcService::iso4a_send_block},
        {"iso14443_4a_get_uid", &NfcService::iso4a_get_uid},
        {"iso14443_4a_set_uid", &NfcService::iso4a_set_uid},
        {"iso14443_4a_get_base_data", &NfcService::iso4a_get_base_data},
        {"iso14443_4a_get_historical_bytes", &NfcService::iso4a_get_historical_bytes},
        {"iso14443_4a_poller_get_data", &NfcService::poller_get_data},
        // Idle-field truth for the rest of the surface: detection never
        // succeeds without a card, tx is an error, low-level hal accepts.
        {"nfc_poller_check_presence", &NfcService::return_false},
        {"nfc_protocol_get_parent", &NfcService::protocol_get_parent},
        {"nfc_protocol_has_parent", &NfcService::protocol_has_parent},
        {"mf_classic_poller_sync_write_block", &NfcService::mfc_sync_write_block},
        {"mf_classic_poller_sync_read_block", &NfcService::mfc_sync_read_block},
        {"mf_classic_poller_sync_auth", &NfcService::mfc_sync_auth},
        {"mf_classic_poller_sync_detect_type", &NfcService::mfc_sync_detect_type},
        {"nfc_listener_tx", &NfcService::return_false},
        {"nfc_device_load", &NfcService::device_load},
        {"nfc_device_save", &NfcService::device_save_impl},
        {"nfc_device_get_protocol_name", &NfcService::device_get_protocol_name},
        // crypto1 — pure cipher math, bit-exact port of
        // lib/nfc/helpers/crypto1.c. Auth frames built here forward to real
        // cards through the live transceive bridge.
        {"crypto1_alloc", &NfcService::crypto1_alloc},
        {"crypto1_free", &NfcService::crypto1_free},
        {"crypto1_reset", &NfcService::crypto1_reset},
        {"crypto1_init", &NfcService::crypto1_init},
        {"crypto1_bit", &NfcService::crypto1_bit},
        {"crypto1_byte", &NfcService::crypto1_byte},
        {"crypto1_word", &NfcService::crypto1_word},
        {"crypto1_prng_successor", &NfcService::crypto1_prng_successor},
        {"crypto1_is_weak_prng_nonce", &NfcService::crypto1_is_weak_prng_nonce},
        {"crypto1_lfsr_rollback_word", &NfcService::crypto1_lfsr_rollback_word},
        {"crypto1_nonce_matches_encrypted_parity_bits", &NfcService::crypto1_nonce_matches_encrypted_parity_bits},
        {"crypto1_decrypt_nt_enc", &NfcService::crypto1_decrypt_nt_enc},
        {"crypto1_decrypt", &NfcService::crypto1_decrypt},
        {"crypto1_encrypt", &NfcService::crypto1_encrypt},
        {"crypto1_encrypt_reader_nonce", &NfcService::crypto1_encrypt_reader_nonce},
        // Pure-math helpers the guest poller chain imports directly —
        // crc_append runs immediately before crypto1_encrypt in the nested
        // auth flow, so these are load-bearing for the whole path.
        {"nfc_util_even_parity8", &NfcService::nfc_util_even_parity8},
        {"nfc_util_even_parity32", &NfcService::nfc_util_even_parity32},
        {"nfc_util_odd_parity8", &NfcService::nfc_util_odd_parity8},
        {"nfc_util_odd_parity", &NfcService::nfc_util_odd_parity},
        {"iso14443_crc_append", &NfcService::iso14443_crc_append},
        {"iso14443_crc_check", &NfcService::iso14443_crc_check},
        {"iso14443_crc_trim", &NfcService::iso14443_crc_trim},
        {"bit_lib_bytes_to_num_be", &NfcService::bit_lib_bytes_to_num_be},
        {"bit_lib_bytes_to_num_le", &NfcService::bit_lib_bytes_to_num_le},
        {"bit_lib_num_to_bytes_be", &NfcService::bit_lib_num_to_bytes_be},
        {"bit_lib_num_to_bytes_le", &NfcService::bit_lib_num_to_bytes_le},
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

void NfcService::notify_card_detected(
    const std::vector<std::uint32_t>& protocols,
    const std::vector<std::uint8_t>& uid,
    std::uint16_t atqa,
    std::uint8_t sak,
    const std::vector<std::uint8_t>& memory,
    const std::vector<std::uint8_t>& version,
    const std::vector<std::uint8_t>& signature,
    const std::vector<std::uint8_t>& historical_bytes) {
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
    // The sync chain is backed through the operation-level bridge — crypto1
    // auth frames can NOT cross a byte-oriented radio (the handshake mixes
    // encrypted parity bits into the wire stream, which host controllers
    // generate in hardware), so auth/read/write compose over the high-level
    // MifareClassic session instead. Without a live card the report is
    // still truthful: operations fail with honest errors exactly like
    // firmware on a removed card.
    if((sak == 0x08 || sak == 0x18 || sak == 0x09 || sak == 0x10 || sak == 0x11) && has_3a &&
       std::find(card_.protocols.begin(), card_.protocols.end(), protocol_mf_classic) == card_.protocols.end()) {
        card_.protocols.push_back(protocol_mf_classic);
    }
    // iso14443-4a: sak bit 0x20 is the rf-layer truth that the card speaks
    // T=CL, and the poller chain is genuinely backed — activation is
    // synthesized host-side and send_block exchanges real APDU payloads
    // through the IsoDep bridge. Classic/ultralight saks never carry the
    // bit, so the enrichment is mutually exclusive with them in practice.
    constexpr std::uint32_t protocol_iso14443_4a = 2;
    if((sak & 0x20u) != 0 && has_3a &&
       std::find(card_.protocols.begin(), card_.protocols.end(), protocol_iso14443_4a) == card_.protocols.end()) {
        card_.protocols.push_back(protocol_iso14443_4a);
    }
    card_.uid = uid;
    if(card_.uid.size() > 10) card_.uid.resize(10);
    card_.atqa = atqa;
    card_.sak = sak;
    card_.memory = memory;
    card_.version = version;
    card_.signature = signature;
    card_.historical_bytes = historical_bytes;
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
            if(poller->protocol == 6 && poller->running) {
                // Reset drops the whole chain back to idle without the
                // read — re-activation starts over, exactly the firmware
                // semantics of NfcCommandReset mid-activation.
                if(command == 1) {
                    poller->mfu_stage = 0;
                } else {
                    advance_mfu_chain(*poller, memory);
                }
            }
        }
    }
    if(!card_.present) return;
    for(std::uint32_t handle : poller_handles_) {
        auto poller = handles_->get<PollerObject>(handle);
        if(poller) maybe_emit_activation(*poller, memory, time_ms);
    }
}

bool NfcService::write_activation_data(PollerObject& poller, GuestMemory& memory) {
    if(poller.protocol == 2) {
        // iso14443-4a block layout (96 bytes):
        //   +0..15  Iso14443_3aData (uid/atqa/sak, byte-packed as in firmware)
        //   +16..31 Iso14443_4aData struct: base ptr @16 -> +0, ats tl/t0/ta/tb/tc
        //           @20..24, pad, t1_tk ptr @28 (null — SimpleArray internals are
        //           never guest-dereferenced, the accessor is implemented natively)
        //   +32..39 Iso14443_4aPollerEvent: type @32, data ptr @36 -> +40
        //   +40..43 error union (zero = None)
        //   +48..51 historical byte count, +52.. historical bytes backing
        if(poller.data_block.value == 0) {
            auto alloc = heap_->allocate(96, 4);
            if(!alloc) return false;
            poller.data_block = alloc.value();
        }
        std::vector<std::byte> block(96, std::byte{0});
        for(std::size_t i = 0; i < card_.uid.size() && i < 10; ++i) {
            block[i] = static_cast<std::byte>(card_.uid[i]);
        }
        block[10] = static_cast<std::byte>(card_.uid.size());
        block[11] = static_cast<std::byte>(card_.atqa & 0xff);
        block[12] = static_cast<std::byte>((card_.atqa >> 8) & 0xff);
        block[13] = static_cast<std::byte>(card_.sak);
        const std::uint32_t base = poller.data_block.value;
        const auto put32 = [&block](std::size_t off, std::uint32_t v) {
            block[off + 0] = static_cast<std::byte>(v & 0xff);
            block[off + 1] = static_cast<std::byte>((v >> 8) & 0xff);
            block[off + 2] = static_cast<std::byte>((v >> 16) & 0xff);
            block[off + 3] = static_cast<std::byte>((v >> 24) & 0xff);
        };
        put32(16, base + 0);  // iso14443_3a_data points at the embedded 3a struct
        // ATS scalar fields (tl/t0/ta/tb/tc) stay zero: android does not expose
        // the raw ATS, and fabricating timing parameters would be the forbidden
        // lie. Applications that care use get_historical_bytes, which is backed.
        put32(32, 1);  // Iso14443_4aPollerEventTypeReady
        put32(36, base + 40);  // event data -> error union
        const std::size_t hb = card_.historical_bytes.size() < 32 ? card_.historical_bytes.size() : 32;
        put32(48, static_cast<std::uint32_t>(hb));
        for(std::size_t i = 0; i < hb; ++i) {
            block[52 + i] = static_cast<std::byte>(card_.historical_bytes[i]);
        }
        auto written = memory.write(poller.data_block, std::span<const std::byte>(block.data(), block.size()));
        return static_cast<bool>(written);
    }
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
    // Backed poller chains: iso14443-3a (0) through the txrx surface,
    // iso14443-4a (2) through the IsoDep bridge, and mf_ultralight (6)
    // through the host-side read state machine. Classic as a standalone
    // poller stays silent — documented road map.
    if(poller.protocol == 6) {
        maybe_emit_mfu_activation(poller, memory, time_ms);
        return;
    }
    if(poller.protocol != 0 && poller.protocol != 2) return;
    if(!poller.running || poller.callback == 0) return;
    if(poller.emission_pending) return;
    if(time_ms < poller.cooldown_until_ms) return;
    if(card_.uid.empty()) return;
    if(!write_activation_data(poller, memory)) return;
    poller.activated = true;

    GuestWorkItem item;
    item.function = GuestPtr{poller.callback};
    // The protocol event struct sits at a per-protocol offset inside the
    // poller block: +16 for iso14443-3a, +32 for iso14443-4a — matching the
    // layouts write_activation_data materializes.
    const std::uint32_t event_offset = poller.protocol == 2 ? 32u : 16u;
    if(poller.extended) {
        // Extended mode: NfcGenericEventEx by value in r0-r1 — the inner
        // poller instance and the protocol event pointer — context in r2.
        item.args = {
            poller.inner_handle,
            poller.data_block.value + event_offset,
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
            poller.protocol, // NfcProtocol of the activating chain
            poller.inner_handle,
            poller.data_block.value + event_offset,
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
        poller->mfu_stage = 0;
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
    // The data pointer is the protocol's activation struct in guest memory —
    // applications read its fields directly. iso14443-3a data IS the block
    // base; iso14443-4a data sits at +16 behind its embedded 3a struct.
    // Before the first activation the block reads as zeros, matching a
    // freshly allocated firmware data struct.
    auto poller = object_from<PollerObject>(*handles_, invocation);
    if(poller && poller->protocol == 6) {
        // The ultralight poller owns its MfUltralightData from alloc time in
        // firmware; applications probe it even before the first activation.
        if(!ensure_mfu_blocks(*poller, invocation.memory())) {
            invocation.set_result_u32(0);
            return Result<void>::success();
        }
        invocation.set_result_u32(poller->mfu_data_block.value);
        return Result<void>::success();
    }
    if(!poller || (poller->protocol != 0 && poller->protocol != 2)) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::size_t block_size = poller->protocol == 2 ? 96 : 32;
    if(poller->data_block.value == 0) {
        auto alloc = heap_->allocate(block_size, 4);
        if(!alloc) return Result<void>::failure(alloc.error());
        poller->data_block = alloc.value();
        const std::vector<std::byte> zeros(block_size, std::byte{0});
        auto written = invocation.memory().write(
            poller->data_block, std::span<const std::byte>(zeros.data(), zeros.size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(poller->data_block.value + (poller->protocol == 2 ? 16u : 0u));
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

void NfcService::set_transceive_bridge(TransceiveBridge bridge) {
    transceive_bridge_ = std::move(bridge);
}

Result<void> NfcService::nfc_util_even_parity8(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    invocation.set_result_u32(crypto1_even_parity8(static_cast<std::uint8_t>(data)));
    return Result<void>::success();
}

Result<void> NfcService::nfc_util_even_parity32(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    invocation.set_result_u32(crypto1_even_parity32(data));
    return Result<void>::success();
}

Result<void> NfcService::nfc_util_odd_parity8(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    invocation.set_result_u32(crypto1_odd_parity8(static_cast<std::uint8_t>(data)));
    return Result<void>::success();
}

Result<void> NfcService::nfc_util_odd_parity(ApiInvocation& invocation) {
    // nfc_util_odd_parity(src, dst, len): packs per-byte odd parity MSB-first
    // into dst — bit (7 - position) of each output byte, partial tail
    // zero-padded, exactly the firmware loop.
    const std::uint32_t src = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t dst = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(src == 0 || dst == 0 || len == 0 || len > 64) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto raw = invocation.memory().read(GuestPtr{src}, len);
    if(!raw) return Result<void>::failure(raw.error());
    std::vector<std::byte> out((len + 7) / 8, std::byte{0});
    std::uint8_t parity = 0;
    std::uint32_t bit = 0;
    std::size_t out_index = 0;
    for(std::size_t i = 0; i < len; ++i) {
        parity = static_cast<std::uint8_t>(
            parity | (crypto1_odd_parity8(static_cast<std::uint8_t>(raw.value()[i])) << (7u - bit)));
        bit++;
        if(bit == 8) {
            out[out_index++] = static_cast<std::byte>(parity);
            parity = 0;
            bit = 0;
        }
    }
    if(bit) out[out_index] = static_cast<std::byte>(parity);
    (void)invocation.memory().write(GuestPtr{dst}, out);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::iso14443_crc_append(ApiInvocation& invocation) {
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t handle = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto buffer = handles_->get<FuriService::BitBufferObject>(handle);
    if(buffer && buffer->bytes.size() + 2 <= buffer->capacity) {
        const std::uint16_t crc = iso14443_crc_calculate_host(type == 1, buffer->bytes.data(), buffer->bytes.size());
        // crc appended in little-endian memory order — the firmware passes
        // the uint16's own address to append_bytes on a little-endian core.
        buffer->bytes.push_back(static_cast<std::uint8_t>(crc & 0xffu));
        buffer->bytes.push_back(static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
        buffer->parity.push_back(0);
        buffer->parity.push_back(0);
        buffer->size_bits = buffer->bytes.size() * 8;
        // The backing mirror resyncs through the normal service path — but
        // crc consumers read via write_bytes_mid/get_data host-side here, so
        // no direct mirror write is required at this point.
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::iso14443_crc_check(ApiInvocation& invocation) {
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t handle = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    auto buffer = handles_->get<FuriService::BitBufferObject>(handle);
    bool ok = false;
    if(buffer && buffer->bytes.size() > 2) {
        const std::size_t data_size = buffer->bytes.size();
        const std::uint16_t crc_received = static_cast<std::uint16_t>(
            buffer->bytes[data_size - 2] | (static_cast<std::uint16_t>(buffer->bytes[data_size - 1]) << 8u));
        const std::uint16_t crc_calc =
            iso14443_crc_calculate_host(type == 1, buffer->bytes.data(), data_size - 2);
        ok = crc_calc == crc_received;
    }
    invocation.set_result_u32(ok ? 1u : 0u);
    return Result<void>::success();
}

Result<void> NfcService::iso14443_crc_trim(ApiInvocation& invocation) {
    const std::uint32_t handle = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    auto buffer = handles_->get<FuriService::BitBufferObject>(handle);
    if(buffer && buffer->bytes.size() > 2) {
        buffer->bytes.resize(buffer->bytes.size() - 2);
        buffer->parity.resize(buffer->bytes.size());
        buffer->size_bits = buffer->bytes.size() * 8;
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::bit_lib_bytes_to_num_be(ApiInvocation& invocation) {
    const std::uint32_t src = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t len = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint64_t result = 0;
    if(src != 0 && len != 0 && len <= 8) {
        auto raw = invocation.memory().read(GuestPtr{src}, len);
        if(!raw) return Result<void>::failure(raw.error());
        for(std::size_t i = 0; i < len; ++i) {
            result = (result << 8u) | static_cast<std::uint8_t>(raw.value()[i]);
        }
    }
    invocation.set_result_u64(result);
    return Result<void>::success();
}

Result<void> NfcService::bit_lib_bytes_to_num_le(ApiInvocation& invocation) {
    const std::uint32_t src = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t len = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint64_t result = 0;
    if(src != 0 && len != 0 && len <= 8) {
        auto raw = invocation.memory().read(GuestPtr{src}, len);
        if(!raw) return Result<void>::failure(raw.error());
        for(std::size_t i = 0; i < len; ++i) {
            result |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(raw.value()[i])) << (8u * i);
        }
    }
    invocation.set_result_u64(result);
    return Result<void>::success();
}

Result<void> NfcService::bit_lib_num_to_bytes_be(ApiInvocation& invocation) {
    // u64 first arg occupies r0:r1 — the even-pair rule bites only when a
    // preceding argument pushes alignment off; here r0 IS even-aligned.
    const std::uint64_t value =
        static_cast<std::uint64_t>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0) |
        (static_cast<std::uint64_t>(invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0) << 32u);
    const std::uint32_t len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t dest = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    if(dest != 0 && len != 0 && len <= 8) {
        std::vector<std::byte> raw(len);
        std::uint64_t v = value;
        for(std::size_t i = len; i-- > 0;) {
            raw[i] = static_cast<std::byte>(v & 0xffu);
            v >>= 8u;
        }
        (void)invocation.memory().write(GuestPtr{dest}, raw);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::bit_lib_num_to_bytes_le(ApiInvocation& invocation) {
    const std::uint64_t value =
        static_cast<std::uint64_t>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0) |
        (static_cast<std::uint64_t>(invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0) << 32u);
    const std::uint32_t len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t dest = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    if(dest != 0 && len != 0 && len <= 8) {
        std::vector<std::byte> raw(len);
        for(std::size_t i = 0; i < len; ++i) {
            raw[i] = static_cast<std::byte>((value >> (8u * i)) & 0xffu);
        }
        (void)invocation.memory().write(GuestPtr{dest}, raw);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

bool NfcService::ensure_mfu_blocks(PollerObject& poller, GuestMemory& memory) {
    if(poller.mfu_data_block.value != 0) return true;
    auto data = heap_->allocate(mfu_struct_size, 4);
    auto base = heap_->allocate(mfu_base_data_size, 4);
    auto event = heap_->allocate(mfu_event_block_size, 4);
    if(!data || !base || !event) return false;
    poller.mfu_data_block = data.value();
    poller.mfu_base_block = base.value();
    poller.mfu_event_block = event.value();
    std::vector<std::byte> zeros(mfu_struct_size, std::byte{0});
    const std::uint32_t base_ptr = poller.mfu_base_block.value;
    zeros[0] = static_cast<std::byte>(base_ptr & 0xffu);
    zeros[1] = static_cast<std::byte>((base_ptr >> 8u) & 0xffu);
    zeros[2] = static_cast<std::byte>((base_ptr >> 16u) & 0xffu);
    zeros[3] = static_cast<std::byte>((base_ptr >> 24u) & 0xffu);
    auto written = memory.write(
        poller.mfu_data_block, std::span<const std::byte>(zeros.data(), zeros.size()));
    return static_cast<bool>(written);
}

void NfcService::maybe_emit_mfu_activation(
    PollerObject& poller,
    GuestMemory& memory,
    std::uint32_t time_ms) {
    if(!poller.running || poller.callback == 0) return;
    if(poller.emission_pending) return;
    if(time_ms < poller.cooldown_until_ms) return;
    if(card_.uid.empty()) return;
    // The chain advances strictly inside the completion path; a nonzero
    // stage here means the terminal answer has not been consumed yet.
    if(poller.mfu_stage != 0) return;
    if(!ensure_mfu_blocks(poller, memory)) return;

    // Idle state replication: the activation copies the card's iso14443-3a
    // data into the data struct's base block, so applications reading uid
    // straight out of the data object see the presented card.
    std::vector<std::byte> base(14, std::byte{0});
    for(std::size_t i = 0; i < card_.uid.size() && i < 10; ++i) {
        base[i] = static_cast<std::byte>(card_.uid[i]);
    }
    base[iso3a_uid_len_offset] = static_cast<std::byte>(card_.uid.size());
    base[iso3a_atqa_offset] = static_cast<std::byte>(card_.atqa & 0xffu);
    base[iso3a_atqa_offset + 1] = static_cast<std::byte>((card_.atqa >> 8u) & 0xffu);
    base[iso3a_sak_offset] = static_cast<std::byte>(card_.sak);
    if(!memory.write(poller.mfu_base_block, std::span<const std::byte>(base.data(), base.size()))) return;

    // RequestMode emission: the union is zeroed (poller_mode pre-fills to
    // Read, which is zero) and the event struct points at it. The union is
    // writable on purpose — the application answers by overwriting the mode
    // byte, and the completion path reads the answer back.
    std::vector<std::byte> event_block(mfu_event_block_size, std::byte{0});
    const std::uint32_t union_ptr = poller.mfu_event_block.value + mfu_event_union_offset;
    event_block[0] = static_cast<std::byte>(mfu_event_request_mode);
    event_block[4] = static_cast<std::byte>(union_ptr & 0xffu);
    event_block[5] = static_cast<std::byte>((union_ptr >> 8u) & 0xffu);
    event_block[6] = static_cast<std::byte>((union_ptr >> 16u) & 0xffu);
    event_block[7] = static_cast<std::byte>((union_ptr >> 24u) & 0xffu);
    if(!memory.write(
           poller.mfu_event_block,
           std::span<const std::byte>(event_block.data(), event_block.size()))) {
        return;
    }

    GuestWorkItem item;
    item.function = GuestPtr{poller.callback};
    if(poller.extended) {
        item.args = {
            poller.inner_handle,
            poller.mfu_event_block.value,
            poller.context,
            0u,
        };
        item.arg_count = 3;
    } else {
        item.args = {
            6u,  // NfcProtocolMfUltralight — general_event.protocol in firmware
            poller.inner_handle,
            poller.mfu_event_block.value,
            poller.context,
        };
        item.arg_count = 4;
    }
    item.result = std::make_shared<CallbackResult>();
    item.debug_name = "nfc mfu poller request-mode";
    poller.pending_result = item.result;
    poller.emission_pending = true;
    poller.mfu_stage = 1;
    if(work_queue_) work_queue_->push(std::move(item));
    if(std::getenv("NARVAL_TRACE_NFC") != nullptr) {
        std::fprintf(stderr, "[nfc] mfu poller request-mode emitted\n");
    }
}

void NfcService::advance_mfu_chain(PollerObject& poller, GuestMemory& memory) {
    // Stage machine replicating mf_ultralight_poller.c:
    //   1: RequestMode emitted, answer pending     -> read card, emit read event
    //   2: read event consumed                     -> idle (read mode) or emit RequestWriteData (write mode)
    //   3: RequestWriteData emitted, answer pending -> checks + write loop, emit write verdict
    //   4: write verdict consumed                  -> idle
    if(poller.mfu_stage == 4) {
        poller.mfu_stage = 0;
        return;
    }
    if(poller.mfu_stage == 2) {
        if(poller.mfu_mode != 1 || poller.callback == 0) {
            // Read mode (and the unimplemented dict-attack fallback) ends at
            // the read verdict, exactly like firmware halting after ReadSuccess.
            poller.mfu_stage = 0;
            return;
        }
        // Write mode continues past ReadSuccess into RequestWriteData —
        // mf_ultralight_poller_handler_read_success: non-read modes move to
        // the write chain instead of halting.
        std::vector<std::byte> event_block(mfu_event_block_size, std::byte{0});
        event_block[0] = static_cast<std::byte>(mfu_event_request_write_data);
        const std::uint32_t union_ptr = poller.mfu_event_block.value + mfu_event_union_offset;
        event_block[4] = static_cast<std::byte>(union_ptr & 0xffu);
        event_block[5] = static_cast<std::byte>((union_ptr >> 8u) & 0xffu);
        event_block[6] = static_cast<std::byte>((union_ptr >> 16u) & 0xffu);
        event_block[7] = static_cast<std::byte>((union_ptr >> 24u) & 0xffu);
        if(!memory.write(
               poller.mfu_event_block,
               std::span<const std::byte>(event_block.data(), event_block.size()))) {
            poller.mfu_stage = 0;
            return;
        }
        GuestWorkItem item;
        item.function = GuestPtr{poller.callback};
        if(poller.extended) {
            item.args = {poller.inner_handle, poller.mfu_event_block.value, poller.context, 0u};
            item.arg_count = 3;
        } else {
            item.args = {6u, poller.inner_handle, poller.mfu_event_block.value, poller.context};
            item.arg_count = 4;
        }
        item.result = std::make_shared<CallbackResult>();
        item.debug_name = "nfc mfu poller request-write-data";
        poller.pending_result = item.result;
        poller.emission_pending = true;
        poller.mfu_stage = 3;
        if(work_queue_) work_queue_->push(std::move(item));
        if(std::getenv("NARVAL_TRACE_NFC") != nullptr) {
            std::fprintf(stderr, "[nfc] mfu poller request-write-data emitted\n");
        }
        return;
    }
    if(poller.mfu_stage == 3) {
        // The RequestWriteData answer is the write_data pointer sitting at
        // union offset zero — the application points it at its prepared
        // MfUltralightData, exactly like firmware reading the union member.
        std::uint32_t verdict = mfu_event_write_fail;
        std::uint32_t verdict_error = mfu_error_protocol;
        bool write_ok = false;
        auto union_bytes = memory.read(
            GuestPtr{poller.mfu_event_block.value + mfu_event_union_offset}, 4);
        const std::uint32_t write_data_ptr = union_bytes
            ? static_cast<std::uint8_t>(union_bytes.value()[0]) |
                  (static_cast<std::uint32_t>(static_cast<std::uint8_t>(union_bytes.value()[1])) << 8u) |
                  (static_cast<std::uint32_t>(static_cast<std::uint8_t>(union_bytes.value()[2])) << 16u) |
                  (static_cast<std::uint32_t>(static_cast<std::uint8_t>(union_bytes.value()[3])) << 24u)
            : 0;
        if(write_data_ptr != 0) {
            verdict = run_mfu_write_chain(memory, write_data_ptr, write_ok, verdict_error);
        }
        std::vector<std::byte> event_block(mfu_event_block_size, std::byte{0});
        event_block[0] = static_cast<std::byte>(verdict);
        const std::uint32_t union_ptr = poller.mfu_event_block.value + mfu_event_union_offset;
        event_block[4] = static_cast<std::byte>(union_ptr & 0xffu);
        event_block[5] = static_cast<std::byte>((union_ptr >> 8u) & 0xffu);
        event_block[6] = static_cast<std::byte>((union_ptr >> 16u) & 0xffu);
        event_block[7] = static_cast<std::byte>((union_ptr >> 24u) & 0xffu);
        if(verdict == mfu_event_write_fail) {
            // WriteFail carries the error enum at union offset zero.
            event_block[mfu_event_union_offset] = static_cast<std::byte>(verdict_error & 0xffu);
        }
        if(!memory.write(
               poller.mfu_event_block,
               std::span<const std::byte>(event_block.data(), event_block.size()))) {
            poller.mfu_stage = 0;
            return;
        }
        GuestWorkItem item;
        item.function = GuestPtr{poller.callback};
        if(poller.extended) {
            item.args = {poller.inner_handle, poller.mfu_event_block.value, poller.context, 0u};
            item.arg_count = 3;
        } else {
            item.args = {6u, poller.inner_handle, poller.mfu_event_block.value, poller.context};
            item.arg_count = 4;
        }
        item.result = std::make_shared<CallbackResult>();
        item.debug_name = "nfc mfu poller write verdict";
        poller.pending_result = item.result;
        poller.emission_pending = true;
        poller.mfu_stage = 4;
        if(work_queue_) work_queue_->push(std::move(item));
        if(std::getenv("NARVAL_TRACE_NFC") != nullptr) {
            std::fprintf(stderr, "[nfc] mfu poller write verdict event=%u\n", verdict);
        }
        return;
    }
    if(poller.mfu_stage != 1) return;
    if(poller.callback == 0) {
        poller.mfu_stage = 0;
        return;
    }

    // The application's RequestMode answer sits in the union's mode byte —
    // captured here because the mode decides whether the chain continues
    // past ReadSuccess into the write states.
    auto mode_bytes = memory.read(
        GuestPtr{poller.mfu_event_block.value + mfu_event_union_offset}, 1);
    poller.mfu_mode = mode_bytes ? static_cast<std::uint8_t>(mode_bytes.value()[0]) : 0;

    MfuCardRead read = host_read_ultralight();
    write_mfu_data(memory, poller.mfu_data_block.value, read);

    const bool failed = read.error != mfu_error_none;
    std::vector<std::byte> event_block(mfu_event_block_size, std::byte{0});
    event_block[0] = static_cast<std::byte>(failed ? mfu_event_read_failed : mfu_event_read_success);
    const std::uint32_t union_ptr = poller.mfu_event_block.value + mfu_event_union_offset;
    event_block[4] = static_cast<std::byte>(union_ptr & 0xffu);
    event_block[5] = static_cast<std::byte>((union_ptr >> 8u) & 0xffu);
    event_block[6] = static_cast<std::byte>((union_ptr >> 16u) & 0xffu);
    event_block[7] = static_cast<std::byte>((union_ptr >> 24u) & 0xffu);
    if(failed) {
        // ReadFailed carries the error in the union — a single-byte enum at
        // union offset zero under -fshort-enums.
        event_block[mfu_event_union_offset] = static_cast<std::byte>(read.error & 0xffu);
    }
    if(!memory.write(
           poller.mfu_event_block,
           std::span<const std::byte>(event_block.data(), event_block.size()))) {
        poller.mfu_stage = 0;
        return;
    }

    GuestWorkItem item;
    item.function = GuestPtr{poller.callback};
    if(poller.extended) {
        item.args = {poller.inner_handle, poller.mfu_event_block.value, poller.context, 0u};
        item.arg_count = 3;
    } else {
        item.args = {6u, poller.inner_handle, poller.mfu_event_block.value, poller.context};
        item.arg_count = 4;
    }
    item.result = std::make_shared<CallbackResult>();
    item.debug_name = failed ? "nfc mfu poller read-failed" : "nfc mfu poller read-success";
    poller.pending_result = item.result;
    poller.emission_pending = true;
    poller.mfu_stage = 2;
    if(work_queue_) work_queue_->push(std::move(item));
    if(std::getenv("NARVAL_TRACE_NFC") != nullptr) {
        std::fprintf(
            stderr, "[nfc] mfu poller read %s: type=%u pages=%u/%u mode=%u\n",
            failed ? "failed" : "success",
            read.type, read.pages_read, read.pages_total, poller.mfu_mode);
    }
}

std::uint32_t NfcService::run_mfu_write_chain(
    GuestMemory& memory, std::uint32_t write_data_ptr, bool& wrote, std::uint32_t& error_out) {
    // mf_ultralight_poller_handler_request_write_data checks +
    // handler_write_pages loop, run synchronously: the backing answers
    // writes in-place, so the per-page iteration of the firmware machine
    // (one page per activation cycle) collapses into one pass with the same
    // observable end state — either every page mutated or the failure
    // verdict with the firmware error.
    wrote = false;
    error_out = mfu_error_protocol;

    auto type_byte = memory.read(GuestPtr{write_data_ptr + mfu_type_offset}, 1);
    if(!type_byte) return mfu_event_write_fail;
    const std::uint32_t write_type = static_cast<std::uint8_t>(type_byte.value()[0]);

    // The presented card's own type comes from a fresh read of the backing —
    // the same data the ReadSuccess phase reported.
    MfuCardRead tag = host_read_ultralight();
    if(tag.error != mfu_error_none) {
        error_out = tag.error;
        return mfu_event_write_fail;
    }
    if(write_type != tag.type) {
        return mfu_event_card_mismatch;
    }

    const std::uint32_t features = tag.type < 12 ? mfu_feature_sets[tag.type] : 0;
    // Password-gated write protection: firmware requires a successful auth
    // for password-capable types. The snapshot cannot verify passwords (the
    // bytes are masked in any real image), but the card's own AUTH0 byte
    // decides whether protection is active at all: with authlim/auth0 in
    // the factory state no page is actually password-protected, exactly the
    // blank-ntag case write applications target. Active protection without
    // auth is the honest CardLocked.
    if((features & 0x100u) != 0) {
        const std::uint32_t cfg = tag.type < 12 ? mfu_config_pages[tag.type] : 0;
        bool protection_active = false;
        if(cfg != 0 && tag.pages.size() >= (cfg + 1) * 4u + 4u) {
            const std::uint8_t auth0 = tag.pages[cfg * 4u + 3u];
            const std::uint8_t authlim = tag.pages[cfg * 4u + 0u];
            // AUTH0 = first protected page; 0xff (or beyond memory) disables
            // protection entirely. AUTH0 inside memory means the tail is
            // password-gated.
            if(auth0 != 0xffu && auth0 < tag.pages_total) protection_active = true;
            (void)authlim;
        }
        if(protection_active) {
            return mfu_event_card_locked;
        }
    }

    // Static lock bits: page 2 bytes 2-3 — firmware rejects the card
    // wholesale when either byte is nonzero, no per-page nuance.
    if(tag.pages.size() >= 12u && (tag.pages[10] != 0 || tag.pages[11] != 0)) {
        return mfu_event_card_locked;
    }
    // Dynamic lock bits: the page before the config page, bytes 0-1.
    if((features & 0x4000u) != 0) {
        const std::uint32_t cfg = tag.type < 12 ? mfu_config_pages[tag.type] : 0;
        if(cfg >= 1 && tag.pages.size() >= (cfg - 1) * 4u + 2u) {
            if(tag.pages[(cfg - 1) * 4u] != 0 || tag.pages[(cfg - 1) * 4u + 1] != 0) {
                return mfu_event_card_locked;
            }
        }
    }

    // WritePages loop: pages 4..end_page out of the application's prepared
    // image. end_page per mf_ultralight_get_write_end_page — config page
    // number, minus one for the ntag21x family, total pages for Origin.
    // The page array in MfUltralightData: 510 entries x 4 bytes at offset
    // 63 — the write loop indexes it exactly like the firmware machine.
    auto pages_bytes = memory.read(
        GuestPtr{write_data_ptr + mfu_pages_offset}, 2040);
    if(!pages_bytes) return mfu_event_write_fail;
    std::uint32_t end_page = tag.type < 12 ? mfu_config_pages[tag.type] : 0;
    if(tag.type >= 5 && tag.type <= 7) end_page -= 1; // NTAG213/215/216
    if(tag.type == 0) end_page = tag.pages_total;
    if(end_page == 0 || end_page > tag.pages_total) end_page = tag.pages_total;

    for(std::uint32_t page = 4; page < end_page; ++page) {
        const std::size_t src = static_cast<std::size_t>(page) * 4u;
        if(src + 4 > pages_bytes.value().size()) break;
        std::vector<std::uint8_t> frame = {mfu_cmd_write_page, static_cast<std::uint8_t>(page & 0xffu)};
        for(std::size_t i = 0; i < 4; ++i) {
            frame.push_back(static_cast<std::uint8_t>(pages_bytes.value()[src + i]));
        }
        auto answer = txrx_exchange(frame);
        if(!answer) {
            error_out = mfu_error_timeout;
            return mfu_event_write_fail;
        }
    }
    wrote = true;
    return mfu_event_write_success;
}

} // namespace narval
