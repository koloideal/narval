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

// One frame exchange against whatever backing is truthful right now. The
// live bridge takes precedence whenever the host can talk to the real card:
// interactive commands (crypto1 auth, writes) are dynamic by nature and no
// snapshot can answer them. Timeouts coming back from the bridge are the
// card's own truth — there is deliberately no fallback to the detection-time
// image, because answering a command the live card just refused would be
// fabrication. Payload in, payload out — crc bookkeeping stays at the API
// surface because it depends on which entry point the guest used.
std::optional<std::vector<std::uint8_t>> NfcService::txrx_exchange(const std::vector<std::uint8_t>& frame) {
    if(frame.empty() || !card_.present) return std::nullopt;
    if(transceive_bridge_) {
        std::vector<std::uint8_t> live = transceive_bridge_(frame);
        if(live.empty()) return std::nullopt;
        return live;
    }
    const std::uint8_t command = frame[0];
    if(command == mfu_cmd_read && frame.size() >= 2 && !card_.memory.empty()) {
        // Mifare Ultralight READ: 16 bytes covering pages N..N+3 with
        // wrap-around inside the answer window at the memory end. A start
        // page beyond the memory end is NAKed by silicon instead — the
        // empirical evidence is firmware's own NTAG203 detection, which
        // probes page 41 and only detects because smaller cards refuse it.
        std::vector<std::uint8_t> response;
        const std::size_t page_count = card_.memory.size() / 4u;
        if(frame[1] >= page_count) return std::nullopt;
        const std::size_t start_page = frame[1];
        for(std::size_t i = 0; i < 16; ++i) {
            const std::size_t page = (start_page + i / 4u) % page_count;
            response.push_back(card_.memory[page * 4u + i % 4u]);
        }
        return response;
    }
    if(command == mfu_cmd_write_page && frame.size() >= 6 && !card_.memory.empty()) {
        // Ultralight WRITE: 4 bytes at page N. The snapshot is a writable
        // virtual card — mutation is what real silicon does, so the image
        // updates and subsequent reads see the new content. Pages 0-1 carry
        // the uid and are factory-frozen on real silicon; writes there time
        // out honestly. Lock-bit write protection is enforced at the poller
        // chain level (the CardLocked check), not here — the frames of apps
        // driving raw writes against locked pages are a documented edge.
        const std::size_t page_count = card_.memory.size() / 4u;
        const std::size_t page = frame[1];
        if(page < 2 || page >= page_count) return std::nullopt;
        for(std::size_t i = 0; i < 4; ++i) {
            card_.memory[page * 4u + i] = frame[2 + i];
        }
        // ACK is a 4-bit nibble on the wire; inside the host chain a
        // non-empty answer is the success signal by construction.
        return std::vector<std::uint8_t>{0x0a};
    }
    if(command == mfu_cmd_read_counter && frame.size() >= 2 && !card_.memory.empty()) {
        // READ_CNT: the counter is monotonic hardware state, not memory —
        // but the snapshot is narval's own virtual card and a fresh one
        // reads zero on every counter, so zeroed answers are the card's
        // truth rather than invention. NTAG21x carry three counters; the
        // answer is the 3-byte value little-endian on the wire.
        if(frame[1] < 3) return std::vector<std::uint8_t>{0x00, 0x00, 0x00};
        return std::nullopt;
    }
    if(command == mfu_cmd_check_tearing && frame.size() >= 2 && !card_.memory.empty()) {
        // CHECK_TEARING: tearing flags signal interrupted writes; a virtual
        // card whose writes complete atomically in host memory never tears —
        // the zero flag is again the card's own truth.
        if(frame[1] < 3) return std::vector<std::uint8_t>{0x00};
        return std::nullopt;
    }
    if(command == mfu_cmd_get_version && !card_.version.empty()) {
        // GET_VERSION: replay the bytes the silicon itself answered at
        // detection. Type inference from memory size would be guesswork —
        // the capture is the truth by construction.
        return card_.version;
    }
    if(command == mfu_cmd_read_signature && !card_.signature.empty()) {
        return card_.signature;
    }
    // Everything else — HALT (whose correct answer is silence), WRITE,
    // PWD_AUTH, counters — honestly times out the way cards without those
    // features do. PWD_AUTH in particular cannot be reconstructed from the
    // snapshot: the password bytes are masked in any read image, so an
    // answered authentication would be invention, not emulation. Pollers
    // degrade gracefully; the live bridge covers the truthful cases.
    return std::nullopt;
}

Result<void> NfcService::iso3a_poller_txrx(ApiInvocation& invocation) {
    // Card-emulation transceive: firmware ultralight-family operations drive
    // everything through this one primitive, so answering truthfully here
    // unlocks the whole read chain. CRC does not go into the rx buffer at
    // the standard-frame level — the radio validates it and reports validity
    // through the error code, so guest protocol logic expects exactly the
    // payload bytes and rejects longer frames as protocol errors. Raw entry
    // points are the inverse: callers append crc to tx themselves and expect
    // it on rx.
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
    const std::uint8_t command = tx->bytes[0];
    const bool raw_entry = std::string(invocation.placement().name) != "iso14443_3a_poller_send_standard_frame";

    std::vector<std::uint8_t> wire = tx->bytes;
    if(raw_entry && wire.size() > 2) {
        // Raw callers append crc themselves; the host radio layer adds it
        // again on transmit, so the trailing crc bytes must not go twice.
        wire.resize(wire.size() - 2);
    }
    auto answer = txrx_exchange(wire);
    if(!answer) {
        if(trace_nfc) {
            std::fprintf(stderr, "[nfc] txrx cmd=%02x txlen=%zu -> timeout\n", command, tx->bytes.size());
        }
        invocation.set_result_u32(iso3a_error_timeout);
        return Result<void>::success();
    }
    std::vector<std::uint8_t> response = std::move(answer.value());
    if(raw_entry) {
        const std::uint16_t crc = crc16_iso14443a(response.data(), response.size());
        response.push_back(static_cast<std::uint8_t>(crc & 0xffu));
        response.push_back(static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
    }
    fill_rx_bit_buffer(*rx, response);
    if(trace_nfc) {
        std::fprintf(
            stderr, "[nfc] txrx cmd=%02x txlen=%zu -> rxlen=%zu (%s%s)\n",
            command, tx->bytes.size(), rx->bytes.size(),
            raw_entry ? "raw+crc" : "standard",
            transceive_bridge_ ? " live" : "");
    }
    invocation.set_result_u32(iso3a_error_none);
    return Result<void>::success();
}

Result<void> NfcService::iso3a_poller_sync_read(ApiInvocation& invocation) {
    // Firmware: a blocking activation composition — the observable contract
    // is the caller's struct filled with the activation data plus the error
    // code. Identical in effect to iso3a_poller_activate with the data
    // pointer in a different argument slot (r1 here, r0 there).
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

Result<void> NfcService::iso3a_reset(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(data != 0) {
        std::vector<std::byte> zeros(iso3a_struct_size, std::byte{0});
        (void)invocation.memory().write(
            GuestPtr{data}, std::span<const std::byte>(zeros.data(), zeros.size()));
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::poller_trx(ApiInvocation& invocation) {
    // Raw type-A transceive through the poller surface: payload in, payload
    // out through the same backing as every other frame exchange. NfcError
    // values: None=0 — timeout answers as nonzero the way the firmware
    // reports failed radio transactions.
    auto tx_handle = invocation.arg32(1);
    auto rx_handle = invocation.arg32(2);
    if(!tx_handle || !rx_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "poller_trx args"));
    }
    auto tx = handles_->get<FuriService::BitBufferObject>(tx_handle.value());
    auto rx = handles_->get<FuriService::BitBufferObject>(rx_handle.value());
    if(!tx || !rx || tx->bytes.empty()) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    auto answer = txrx_exchange(tx->bytes);
    if(!answer) {
        invocation.set_result_u32(1);
        return Result<void>::success();
    }
    fill_rx_bit_buffer(*rx, std::move(answer.value()));
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ============================================================================
// crypto1 — bit-exact host-side port of lib/nfc/helpers/crypto1.c.
//
// Provenance: the algorithm comes from proxmark3 (as the firmware source
// states) through the flipper firmware transliteration; this port copies the
// firmware code bit for bit with zero algorithmic changes. Helper math
// (FURI_BIT, even/odd parity, bytes_to_num_be) is ported from
// lib/nfc/helpers/nfc_util.c and lib/bit_lib/bit_lib.c.
//
// ABI notes, verified against ground truth before implementation:
// - crypto1_init(crypto, key): AAPCS passes 64-bit arguments in even/odd
//   register pairs, so with the object pointer in r0 the key CANNOT land in
//   r1:r2 (odd start) — it arrives in r2:r3 with r1 unused. Verified two
//   ways: the compiled crypto1_init inside nfc_magic.fap reads r2/r3 as the
//   64-bit value and never reads r1 as input, and a clang cortex-m4/hardfp
//   compile of the same signature emits `strd r2, r3, [r0]`. Exactly the
//   silent arg-order trap class of invariant 4.1.11.
// - crypto1_decrypt_nt_enc(cuid, nt_enc, key-by-value): MfClassicKey is a
//   6-byte composite. AAPCS passes small composites as consecutive
//   word-aligned little-endian container chunks — bytes 0..3 in r2, bytes
//   4..5 in the low half of r3 (verified by clang disassembly: data[0] read
//   from r2&0xff, data[4] from r3&0xff, data[5] from (r3>>8)&0xff).
// - crypto1_encrypt_reader_nonce: r0=crypto, r2:r3=key (r1 unused), then
//   cuid/nt/nr/out/is_nested all stack-passed contiguously at [sp+0..16],
//   which the arg32 helper reaches at indices 4..8. Verified against the
//   compiled function in nfc_magic.fap: ldr offsets sp+0x30/0x34/0x38/0x3c/
//   0x40 after a 0x30-byte push map exactly to that order.
// ============================================================================

} // namespace narval
