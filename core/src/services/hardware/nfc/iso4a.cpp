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
Result<void> NfcService::iso4a_send_block(ApiInvocation& invocation) {
    // iso14443-4 block exchange is payload-level: firmware encodes the block
    // protocol (pcb chaining, wtx handshakes) inside send_block, exactly like
    // android's IsoDep does inside the nfc controller — so the semantics are
    // payload-in/payload-out on both sides and the bridge is a direct map.
    // Errors: Iso14443_4aErrorNone=0 NotPresent=1 Protocol=2 Timeout=3.
    constexpr std::uint32_t error_timeout = 3;
    auto tx_handle = invocation.arg32(1);
    auto rx_handle = invocation.arg32(2);
    if(!tx_handle || !rx_handle) {
        return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "send_block args"));
    }
    auto tx = handles_->get<FuriService::BitBufferObject>(tx_handle.value());
    auto rx = handles_->get<FuriService::BitBufferObject>(rx_handle.value());
    if(!tx || !rx) {
        invocation.set_result_u32(error_timeout);
        return Result<void>::success();
    }
    const bool trace_nfc = std::getenv("NARVAL_TRACE_NFC") != nullptr;
    if(!card_.present || !iso_dep_bridge_) {
        // No card in the field or no live transport: the honest answer is
        // the timeout a real poller would observe — never a fabricated ack.
        invocation.set_result_u32(error_timeout);
        return Result<void>::success();
    }
    std::vector<std::uint8_t> live = iso_dep_bridge_(tx->bytes);
    if(live.empty()) {
        if(trace_nfc) {
            std::fprintf(stderr, "[nfc] send_block txlen=%zu -> timeout (live)\n", tx->bytes.size());
        }
        invocation.set_result_u32(error_timeout);
        return Result<void>::success();
    }
    fill_rx_bit_buffer(*rx, live);
    if(trace_nfc) {
        std::fprintf(stderr, "[nfc] send_block txlen=%zu -> rxlen=%zu (live)\n", tx->bytes.size(), live.size());
    }
    invocation.set_result_u32(0); // Iso14443_4aErrorNone
    return Result<void>::success();
}

Result<void> NfcService::iso4a_get_base_data(ApiInvocation& invocation) {
    // Iso14443_4aData.iso14443_3a_data is a pointer at struct offset zero —
    // read it out of guest memory rather than assuming interior layout.
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto ptr_bytes = invocation.memory().read(GuestPtr{data}, 4);
    if(!ptr_bytes) return Result<void>::failure(ptr_bytes.error());
    const std::uint32_t base = static_cast<std::uint32_t>(ptr_bytes.value()[0]) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[1]) << 8) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[2]) << 16) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[3]) << 24);
    invocation.set_result_u32(base);
    return Result<void>::success();
}

Result<void> NfcService::iso4a_get_uid(ApiInvocation& invocation) {
    // Firmware semantics: follow the base-data pointer and answer with the
    // 3a struct's embedded uid array — the struct address itself is the uid
    // pointer, exactly like iso14443_3a_get_uid.
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t len_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto ptr_bytes = invocation.memory().read(GuestPtr{data}, 4);
    if(!ptr_bytes) return Result<void>::failure(ptr_bytes.error());
    const std::uint32_t base = static_cast<std::uint32_t>(ptr_bytes.value()[0]) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[1]) << 8) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[2]) << 16) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[3]) << 24);
    if(base == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto len_bytes = invocation.memory().read(GuestPtr{base + iso3a_uid_len_offset}, 1);
    if(!len_bytes) return Result<void>::failure(len_bytes.error());
    if(len_out != 0) {
        auto written = invocation.memory().write_u32(
            GuestPtr{len_out}, static_cast<std::uint32_t>(len_bytes.value()[0]));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(base);
    return Result<void>::success();
}

Result<void> NfcService::iso4a_set_uid(ApiInvocation& invocation) {
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t uid_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t uid_len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    if(data == 0 || uid_ptr == 0 || uid_len == 0 || uid_len > 10) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto ptr_bytes = invocation.memory().read(GuestPtr{data}, 4);
    if(!ptr_bytes) return Result<void>::failure(ptr_bytes.error());
    const std::uint32_t base = static_cast<std::uint32_t>(ptr_bytes.value()[0]) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[1]) << 8) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[2]) << 16) |
        (static_cast<std::uint32_t>(ptr_bytes.value()[3]) << 24);
    if(base == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto uid = invocation.memory().read(GuestPtr{uid_ptr}, uid_len);
    if(!uid) return Result<void>::failure(uid.error());
    std::vector<std::byte> block(11, std::byte{0});
    for(std::size_t i = 0; i < uid_len; ++i) block[i] = uid.value()[i];
    block[10] = static_cast<std::byte>(uid_len);
    auto written = invocation.memory().write(GuestPtr{base}, std::span<const std::byte>(block.data(), block.size()));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::iso4a_get_historical_bytes(ApiInvocation& invocation) {
    // The backing lives inside the poller block past the data struct: count
    // at data+32, bytes at data+36 — placed there by write_activation_data.
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t count_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto count_bytes = invocation.memory().read(GuestPtr{data + 32}, 4);
    if(!count_bytes) return Result<void>::failure(count_bytes.error());
    const std::uint32_t count = static_cast<std::uint32_t>(count_bytes.value()[0]) |
        (static_cast<std::uint32_t>(count_bytes.value()[1]) << 8) |
        (static_cast<std::uint32_t>(count_bytes.value()[2]) << 16) |
        (static_cast<std::uint32_t>(count_bytes.value()[3]) << 24);
    if(count_out != 0) {
        auto written = invocation.memory().write_u32(GuestPtr{count_out}, count);
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(data + 36);
    return Result<void>::success();
}

void NfcService::set_iso_dep_bridge(TransceiveBridge bridge) {
    iso_dep_bridge_ = std::move(bridge);
}

} // namespace narval
