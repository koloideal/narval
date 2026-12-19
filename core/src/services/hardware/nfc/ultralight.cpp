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
Result<void> NfcService::mfu_get_pages_total(ApiInvocation& invocation) {
    // Pure geometry: type in r0, table lookup — firmware furi_check-crashes
    // out of range, the host answers zero instead of killing the runtime.
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    const std::uint32_t result = type < 12 ? mfu_total_pages[type] : 0;
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_config_page_num(ApiInvocation& invocation) {
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    const std::uint32_t result = type < 12 ? mfu_config_pages[type] : 0;
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_type_by_version(ApiInvocation& invocation) {
    // MfUltralightVersion is 8 byte-sized fields — no padding, no width
    // traps. Type inference exactly per mf_ultralight.c: storage_size keys
    // most branches, ntag-i2c keys off subtype/major/minor first.
    const std::uint32_t version_ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(version_ptr == 0) {
        invocation.set_result_u32(0); // MfUltralightTypeOrigin
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{version_ptr}, 8);
    if(!bytes) return Result<void>::failure(bytes.error());
    const std::uint8_t prod_subtype = static_cast<std::uint8_t>(bytes.value()[3]);
    const std::uint8_t prod_ver_major = static_cast<std::uint8_t>(bytes.value()[4]);
    const std::uint8_t prod_ver_minor = static_cast<std::uint8_t>(bytes.value()[5]);
    const std::uint8_t storage_size = static_cast<std::uint8_t>(bytes.value()[6]);

    invocation.set_result_u32(
        mfu_infer_type(prod_subtype, prod_ver_major, prod_ver_minor, storage_size));
    return Result<void>::success();
}

// ============================================================================
// Host-side ultralight read engine — the firmware poller's read mode
// replicated as one synchronous transaction. In firmware the same sequence
// is spread over many activation cycles because each step is a real radio
// exchange; here the backing (snapshot emulator or live bridge) answers
// synchronously, so the whole read completes inside one pump. The observable
// contract — what ends up in the MfUltralightData struct, which error comes
// back — follows mf_ultralight_poller.c state by state.
// ============================================================================

std::uint32_t NfcService::mfu_host_read_pages(std::uint32_t start_page, std::uint8_t* out16) {
    auto answer = txrx_exchange({mfu_cmd_read, static_cast<std::uint8_t>(start_page & 0xffu)});
    if(!answer) return mfu_error_timeout;
    if(answer->size() < 16) return mfu_error_protocol;
    std::copy_n(answer->data(), 16, out16);
    return mfu_error_none;
}

std::uint32_t NfcService::mfu_host_version(std::uint8_t* out8) {
    auto answer = txrx_exchange({mfu_cmd_get_version});
    if(!answer) return mfu_error_timeout;
    if(answer->size() < 8) return mfu_error_protocol;
    std::copy_n(answer->data(), 8, out8);
    return mfu_error_none;
}

std::uint32_t NfcService::mfu_host_signature(std::uint8_t* out32) {
    auto answer = txrx_exchange({mfu_cmd_read_signature});
    if(!answer) return mfu_error_timeout;
    if(answer->size() < 32) return mfu_error_protocol;
    std::copy_n(answer->data(), 32, out32);
    return mfu_error_none;
}

NfcService::MfuCardRead NfcService::host_read_ultralight() {
    MfuCardRead out;
    if(!card_.present || card_.uid.empty()) {
        out.error = mfu_error_not_present;
        return out;
    }

    // ReadVersion state: GET_VERSION answers identify the ntag family
    // exactly. When the command times out, firmware falls into the
    // ultralight-c/ntag203 detection chain — replicated here through the
    // same observable probes: the 3des auth probe is skipped honestly
    // (nothing defines the virtual card as UL-C, so the probe's silence is
    // the truth), and the NTAG203 probe is a read of page 41 — answered by
    // 42-page images exactly like real silicon, refused by smaller memory.
    if(mfu_host_version(out.version) == mfu_error_none) {
        out.version_valid = true;
        out.type = mfu_infer_type(out.version[3], out.version[4], out.version[5], out.version[6]);
    } else {
        std::uint8_t probe[16] = {};
        if(mfu_host_read_pages(41, probe) == mfu_error_none) {
            out.type = 1; // MfUltralightTypeNTAG203
        }
    }
    out.pages_total = out.type < 12 ? mfu_total_pages[out.type] : 16;
    out.feature_set = out.type < 12 ? mfu_feature_sets[out.type] : 0x80u;

    // ReadSignature state: only for types whose feature set advertises it.
    if((out.feature_set & 0x2u) != 0) {
        if(mfu_host_signature(out.signature) == mfu_error_none) {
            out.signature_valid = true;
        }
    }

    // ReadPages state. The firmware reads one page per command and uses only
    // the first page of every 16-byte answer; here stride-4 reads exploit the
    // full answer, observably identical because reads are idempotent, at a
    // quarter of the live-bridge round trips. Failure of the very first read
    // is the firmware's ReadFailed condition; a mid-way failure ends the
    // read partial, exactly like a card whose protected tail NAKs.
    out.pages.assign(static_cast<std::size_t>(out.pages_total) * 4u, 0);
    std::uint16_t stored = 0;
    std::uint8_t frame[16] = {};
    while(stored < out.pages_total) {
        if(mfu_host_read_pages(stored, frame) != mfu_error_none) break;
        const std::uint16_t chunk = static_cast<std::uint16_t>(
            std::min<std::uint32_t>(4u, out.pages_total - stored));
        for(std::uint16_t i = 0; i < chunk; ++i) {
            std::copy_n(frame + i * 4, 4, out.pages.data() + (stored + i) * 4u);
        }
        stored = static_cast<std::uint16_t>(stored + chunk);
    }
    out.pages_read = stored;
    if(stored == 0) {
        out.error = mfu_error_protocol;
        return out;
    }

    // ReadCounters state, best-effort like firmware — failures degrade to
    // the next state, never fail the read. The snapshot backing answers
    // with the virtual card's own counter state (a fresh card reads zero);
    // the live bridge answers truthfully. Unanswered frames leave the
    // struct fields zero, which reads exactly like an unanswered card.
    if((out.feature_set & 0x4u) != 0) {
        bool any = false;
        for(std::uint32_t idx = 0; idx < 3; ++idx) {
            auto answer = txrx_exchange(
                {mfu_cmd_read_counter, static_cast<std::uint8_t>(idx)});
            if(!answer || answer->size() < 3) continue;
            out.counters[idx] = static_cast<std::uint32_t>(answer->at(0)) |
                (static_cast<std::uint32_t>(answer->at(1)) << 8u) |
                (static_cast<std::uint32_t>(answer->at(2)) << 16u);
            any = true;
        }
        out.counters_valid = any;
    }

    // TryDefaultPass state shape: with password-capable types the firmware
    // attempts the factory default when authlim permits, and — crucially —
    // when no authentication succeeded it hides the trailing pwd/pack pages
    // from pages_read, mirroring how locked cards behave. The snapshot
    // cannot verify passwords (they are masked in any read image), so its
    // PWD_AUTH honestly times out; on the live bridge factory cards answer
    // for real and the full page count survives.
    if((out.feature_set & 0x100u) != 0 && out.pages_read == out.pages_total) {
        bool auth_success = false;
        const std::uint32_t cfg = out.type < 12 ? mfu_config_pages[out.type] : 0;
        if(cfg != 0 && cfg + 3 < out.pages_total) {
            const std::uint8_t access = out.pages[(cfg + 1) * 4u];
            if((access & 0x07u) == 0) {
                auto pack = txrx_exchange({mfu_cmd_pwd_auth, 0xff, 0xff, 0xff, 0xff});
                if(pack && pack->size() >= 2) {
                    auth_success = true;
                    for(std::size_t k = 0; k < 4; ++k) {
                        out.pages[cfg * 4u + 8u + k] = std::uint8_t{0xff};
                    }
                    out.pages[cfg * 4u + 12u] = pack.value()[0];
                    out.pages[cfg * 4u + 13u] = pack.value()[1];
                }
            }
        }
        if(!auth_success && out.pages_read >= 2) {
            out.pages_read = static_cast<std::uint16_t>(out.pages_read - 2);
        }
    }
    return out;
}

bool NfcService::write_mfu_data(GuestMemory& memory, std::uint32_t data_ptr, const MfuCardRead& read) {
    if(data_ptr == 0) return false;
    auto head = memory.read(GuestPtr{data_ptr}, 4);
    if(!head) return false;
    const std::uint32_t base_ptr =
        static_cast<std::uint32_t>(head.value()[0]) |
        (static_cast<std::uint32_t>(head.value()[1]) << 8u) |
        (static_cast<std::uint32_t>(head.value()[2]) << 16u) |
        (static_cast<std::uint32_t>(head.value()[3]) << 24u);

    std::vector<std::byte> image(mfu_struct_size, std::byte{0});
    for(std::size_t i = 0; i < 4; ++i) image[i] = head.value()[i];
    image[mfu_type_offset] = static_cast<std::byte>(read.type & 0xffu);
    if(read.version_valid) {
        for(std::size_t i = 0; i < 8; ++i) {
            image[mfu_version_offset + i] = static_cast<std::byte>(read.version[i]);
        }
    }
    if(read.signature_valid) {
        for(std::size_t i = 0; i < 32; ++i) {
            image[mfu_signature_offset + i] = static_cast<std::byte>(read.signature[i]);
        }
    }
    if(read.counters_valid) {
        for(std::size_t c = 0; c < 3; ++c) {
            for(int b = 0; b < 4; ++b) {
                image[mfu_counter_offset + c * 4 + b] =
                    static_cast<std::byte>((read.counters[c] >> (8u * b)) & 0xffu);
            }
        }
    }
    const std::size_t page_bytes = static_cast<std::size_t>(read.pages_read) * 4u;
    for(std::size_t i = 0; i < page_bytes && mfu_pages_offset + i < mfu_struct_size; ++i) {
        image[mfu_pages_offset + i] = static_cast<std::byte>(read.pages[i]);
    }
    image[mfu_pages_read_offset] = static_cast<std::byte>(read.pages_read & 0xffu);
    image[mfu_pages_read_offset + 1] = static_cast<std::byte>((read.pages_read >> 8u) & 0xffu);
    image[mfu_pages_total_offset] = static_cast<std::byte>(read.pages_total & 0xffu);
    image[mfu_pages_total_offset + 1] = static_cast<std::byte>((read.pages_total >> 8u) & 0xffu);
    auto written = memory.write(GuestPtr{data_ptr}, std::span<const std::byte>(image.data(), image.size()));
    if(!written) return false;

    if(base_ptr != 0 && !card_.uid.empty()) {
        std::vector<std::byte> base(14, std::byte{0});
        for(std::size_t i = 0; i < card_.uid.size() && i < 10; ++i) {
            base[i] = static_cast<std::byte>(card_.uid[i]);
        }
        base[iso3a_uid_len_offset] = static_cast<std::byte>(card_.uid.size());
        base[iso3a_atqa_offset] = static_cast<std::byte>(card_.atqa & 0xffu);
        base[iso3a_atqa_offset + 1] = static_cast<std::byte>((card_.atqa >> 8u) & 0xffu);
        base[iso3a_sak_offset] = static_cast<std::byte>(card_.sak);
        written = memory.write(GuestPtr{base_ptr}, std::span<const std::byte>(base.data(), base.size()));
        if(!written) return false;
    }
    return true;
}

// ============================================================================
// Poller-level command operations — one frame exchange each. Applications
// call these inside their own poller callbacks exactly like the firmware's
// sync layer does internally; the instance argument is accepted and ignored
// because the txrx backing is global card state, not per-instance.
// ============================================================================

Result<void> NfcService::mfu_poller_read_page(ApiInvocation& invocation) {
    const std::uint32_t start_page = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t out_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    std::uint8_t frame[16] = {};
    const std::uint32_t error = mfu_host_read_pages(start_page, frame);
    if(error == mfu_error_none && out_ptr != 0) {
        std::byte bytes[16];
        for(std::size_t i = 0; i < 16; ++i) bytes[i] = static_cast<std::byte>(frame[i]);
        auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 16));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_poller_read_version(ApiInvocation& invocation) {
    const std::uint32_t out_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint8_t version[8] = {};
    const std::uint32_t error = mfu_host_version(version);
    if(error == mfu_error_none && out_ptr != 0) {
        std::byte bytes[8];
        for(std::size_t i = 0; i < 8; ++i) bytes[i] = static_cast<std::byte>(version[i]);
        auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 8));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_poller_read_signature(ApiInvocation& invocation) {
    const std::uint32_t out_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint8_t signature[32] = {};
    const std::uint32_t error = mfu_host_signature(signature);
    if(error == mfu_error_none && out_ptr != 0) {
        std::byte bytes[32];
        for(std::size_t i = 0; i < 32; ++i) bytes[i] = static_cast<std::byte>(signature[i]);
        auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 32));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_poller_read_counter(ApiInvocation& invocation) {
    const std::uint32_t counter_num = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t out_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    auto answer = txrx_exchange({mfu_cmd_read_counter, static_cast<std::uint8_t>(counter_num & 0xffu)});
    std::uint32_t error = mfu_error_timeout;
    if(answer) {
        error = mfu_error_none;
        if(out_ptr != 0) {
            std::byte bytes[4] = {};
            for(std::size_t i = 0; i < answer->size() && i < 4; ++i) {
                bytes[i] = static_cast<std::byte>(answer.value()[i]);
            }
            auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 4));
            if(!written) return Result<void>::failure(written.error());
        }
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_poller_read_tearing_flag(ApiInvocation& invocation) {
    const std::uint32_t flag_num = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t out_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    auto answer = txrx_exchange({mfu_cmd_check_tearing, static_cast<std::uint8_t>(flag_num & 0xffu)});
    std::uint32_t error = mfu_error_timeout;
    if(answer && !answer->empty()) {
        error = mfu_error_none;
        if(out_ptr != 0) {
            const std::byte byte[1] = {static_cast<std::byte>(answer.value()[0])};
            auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(byte, 1));
            if(!written) return Result<void>::failure(written.error());
        }
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_poller_write_page(ApiInvocation& invocation) {
    // WRITE is dynamic by nature: the snapshot emulator cannot answer it
    // truthfully (ACK bits are not bytes, and persisted mutation of the
    // image is a documented roadmap item), so the honest timeout stands
    // unless the live bridge forwards the frame to real silicon.
    const std::uint32_t page = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t data_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    std::uint32_t error = mfu_error_timeout;
    if(data_ptr != 0) {
        auto data = invocation.memory().read(GuestPtr{data_ptr}, 4);
        if(!data) return Result<void>::failure(data.error());
        auto answer = txrx_exchange({
            static_cast<std::uint8_t>(0xa2u),
            static_cast<std::uint8_t>(page & 0xffu),
            static_cast<std::uint8_t>(data.value()[0]),
            static_cast<std::uint8_t>(data.value()[1]),
            static_cast<std::uint8_t>(data.value()[2]),
            static_cast<std::uint8_t>(data.value()[3]),
        });
        if(answer) error = mfu_error_none;
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

// ============================================================================
// Sync api — in firmware a blocking composition over the poller machinery
// driven by thread flags. The guest-visible contract is the filled data
// object plus the error code; the blocking itself is a timing detail the
// synchronous host execution satisfies trivially.
// ============================================================================

Result<void> NfcService::mfu_sync_read_card(ApiInvocation& invocation) {
    const std::uint32_t data_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    MfuCardRead read = host_read_ultralight();
    if(read.error == mfu_error_none && data_ptr != 0) {
        if(!write_mfu_data(invocation.memory(), data_ptr, read)) {
            return Result<void>::failure(Error::make(ErrorCode::InvalidArgument, "mfu data write"));
        }
    }
    invocation.set_result_u32(read.error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_sync_read_page(ApiInvocation& invocation) {
    // One-page variant: the 16-byte read answer is clipped to the single
    // page the caller's MfUltralightPage holds, matching the firmware copy.
    const std::uint32_t page = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t out_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    std::uint8_t frame[16] = {};
    const std::uint32_t error = mfu_host_read_pages(page, frame);
    if(error == mfu_error_none && out_ptr != 0) {
        std::byte bytes[4];
        for(std::size_t i = 0; i < 4; ++i) bytes[i] = static_cast<std::byte>(frame[i]);
        auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 4));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_sync_read_version(ApiInvocation& invocation) {
    const std::uint32_t out_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint8_t version[8] = {};
    const std::uint32_t error = mfu_host_version(version);
    if(error == mfu_error_none && out_ptr != 0) {
        std::byte bytes[8];
        for(std::size_t i = 0; i < 8; ++i) bytes[i] = static_cast<std::byte>(version[i]);
        auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 8));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_sync_read_signature(ApiInvocation& invocation) {
    const std::uint32_t out_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    std::uint8_t signature[32] = {};
    const std::uint32_t error = mfu_host_signature(signature);
    if(error == mfu_error_none && out_ptr != 0) {
        std::byte bytes[32];
        for(std::size_t i = 0; i < 32; ++i) bytes[i] = static_cast<std::byte>(signature[i]);
        auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 32));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(error);
    return Result<void>::success();
}

Result<void> NfcService::mfu_sync_read_counter(ApiInvocation& invocation) {
    // Same wire operation as the poller-level primitive — the sync layer in
    // firmware literally composes it — so the implementation delegates.
    return mfu_poller_read_counter(invocation);
}

Result<void> NfcService::mfu_sync_read_tearing_flag(ApiInvocation& invocation) {
    return mfu_poller_read_tearing_flag(invocation);
}

Result<void> NfcService::mfu_sync_write_page(ApiInvocation& invocation) {
    return mfu_poller_write_page(invocation);
}

// ============================================================================
// Pure-data helpers over the materialized MfUltralightData struct.
// ============================================================================

Result<void> NfcService::mfu_copy(ApiInvocation& invocation) {
    // Firmware copies the struct fields and iso14443_3a_copies the base
    // data — the destination keeps its own base-data allocation. Two block
    // copies with the destination base pointer preserved across the first.
    const std::uint32_t dst = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t src = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(dst == 0 || src == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto dst_head = invocation.memory().read(GuestPtr{dst}, 4);
    auto src_image = invocation.memory().read(GuestPtr{src}, mfu_struct_size);
    if(!dst_head || !src_image) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    for(std::size_t i = 0; i < 4; ++i) src_image.value()[i] = dst_head.value()[i];
    auto written = invocation.memory().write(
        GuestPtr{dst}, std::span<const std::byte>(src_image.value().data(), src_image.value().size()));
    if(!written) return Result<void>::failure(written.error());
    const std::uint32_t dst_base =
        static_cast<std::uint32_t>(dst_head.value()[0]) |
        (static_cast<std::uint32_t>(dst_head.value()[1]) << 8u) |
        (static_cast<std::uint32_t>(dst_head.value()[2]) << 16u) |
        (static_cast<std::uint32_t>(dst_head.value()[3]) << 24u);
    auto src_head = invocation.memory().read(GuestPtr{src}, 4);
    if(src_head && dst_base != 0) {
        const std::uint32_t src_base =
            static_cast<std::uint32_t>(src_head.value()[0]) |
            (static_cast<std::uint32_t>(src_head.value()[1]) << 8u) |
            (static_cast<std::uint32_t>(src_head.value()[2]) << 16u) |
            (static_cast<std::uint32_t>(src_head.value()[3]) << 24u);
        if(src_base != 0) {
            auto base = invocation.memory().read(GuestPtr{src_base}, 14);
            if(base) {
                (void)invocation.memory().write(
                    GuestPtr{dst_base}, std::span<const std::byte>(base.value().data(), base.value().size()));
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::mfu_reset(ApiInvocation& invocation) {
    const std::uint32_t ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    if(ptr != 0) {
        auto head = invocation.memory().read(GuestPtr{ptr}, 4);
        if(head) {
            std::vector<std::byte> zeros(mfu_struct_size, std::byte{0});
            for(std::size_t i = 0; i < 4; ++i) zeros[i] = head.value()[i];
            (void)invocation.memory().write(GuestPtr{ptr}, std::span<const std::byte>(zeros.data(), zeros.size()));
            const std::uint32_t base_ptr =
                static_cast<std::uint32_t>(head.value()[0]) |
                (static_cast<std::uint32_t>(head.value()[1]) << 8u) |
                (static_cast<std::uint32_t>(head.value()[2]) << 16u) |
                (static_cast<std::uint32_t>(head.value()[3]) << 24u);
            if(base_ptr != 0) {
                std::vector<std::byte> base_zeros(14, std::byte{0});
                (void)invocation.memory().write(
                    GuestPtr{base_ptr}, std::span<const std::byte>(base_zeros.data(), base_zeros.size()));
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_base_data(ApiInvocation& invocation) {
    const std::uint32_t ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    std::uint32_t base = 0;
    if(ptr != 0) {
        auto head = invocation.memory().read(GuestPtr{ptr}, 4);
        if(head) {
            base = static_cast<std::uint32_t>(head.value()[0]) |
                   (static_cast<std::uint32_t>(head.value()[1]) << 8u) |
                   (static_cast<std::uint32_t>(head.value()[2]) << 16u) |
                   (static_cast<std::uint32_t>(head.value()[3]) << 24u);
        }
    }
    invocation.set_result_u32(base);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_uid(ApiInvocation& invocation) {
    // Chains to the base-data uid exactly like the firmware forwards to
    // iso14443_3a_get_uid — uid sits at offset zero of the base struct, so
    // the returned pointer is the base struct address itself.
    const std::uint32_t ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t len_out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    invocation.set_result_u32(0);
    if(ptr == 0) return Result<void>::success();
    auto head = invocation.memory().read(GuestPtr{ptr}, 4);
    if(!head) return Result<void>::success();
    const std::uint32_t base =
        static_cast<std::uint32_t>(head.value()[0]) |
        (static_cast<std::uint32_t>(head.value()[1]) << 8u) |
        (static_cast<std::uint32_t>(head.value()[2]) << 16u) |
        (static_cast<std::uint32_t>(head.value()[3]) << 24u);
    if(base == 0) return Result<void>::success();
    auto len_byte = invocation.memory().read(GuestPtr{base + iso3a_uid_len_offset}, 1);
    if(len_byte && len_out != 0) {
        (void)invocation.memory().write_u32(GuestPtr{len_out}, static_cast<std::uint32_t>(len_byte.value()[0]));
    }
    invocation.set_result_u32(base);
    return Result<void>::success();
}

Result<void> NfcService::mfu_set_uid(ApiInvocation& invocation) {
    const std::uint32_t ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t uid_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t uid_len = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    invocation.set_result_u32(0);
    if(ptr == 0 || uid_ptr == 0 || uid_len == 0 || uid_len > 10) return Result<void>::success();
    auto head = invocation.memory().read(GuestPtr{ptr}, 4);
    if(!head) return Result<void>::success();
    const std::uint32_t base =
        static_cast<std::uint32_t>(head.value()[0]) |
        (static_cast<std::uint32_t>(head.value()[1]) << 8u) |
        (static_cast<std::uint32_t>(head.value()[2]) << 16u) |
        (static_cast<std::uint32_t>(head.value()[3]) << 24u);
    if(base == 0) return Result<void>::success();
    auto bytes = invocation.memory().read(GuestPtr{uid_ptr}, uid_len);
    if(!bytes) return Result<void>::success();
    (void)invocation.memory().write(
        GuestPtr{base}, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    const std::byte len_byte[1] = {static_cast<std::byte>(uid_len)};
    (void)invocation.memory().write(GuestPtr{base + iso3a_uid_len_offset}, std::span<const std::byte>(len_byte, 1));
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::mfu_is_all_data_read(ApiInvocation& invocation) {
    const std::uint32_t ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    std::uint32_t result = 0;
    if(ptr != 0) {
        auto tail = invocation.memory().read(GuestPtr{ptr + mfu_pages_read_offset}, 4);
        if(tail) {
            const std::uint32_t pages_read =
                static_cast<std::uint32_t>(tail.value()[0]) |
                (static_cast<std::uint32_t>(tail.value()[1]) << 8u);
            const std::uint32_t pages_total =
                static_cast<std::uint32_t>(tail.value()[2]) |
                (static_cast<std::uint32_t>(tail.value()[3]) << 8u);
            result = pages_read == pages_total ? 1 : 0;
        }
    }
    invocation.set_result_u32(result);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_feature_support_set(ApiInvocation& invocation) {
    const std::uint32_t type = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0xff;
    invocation.set_result_u32(type < 12 ? mfu_feature_sets[type] : 0);
    return Result<void>::success();
}

Result<void> NfcService::mfu_support_feature(ApiInvocation& invocation) {
    const std::uint32_t set = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t check = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    invocation.set_result_u32((set & check) != 0 ? 1 : 0);
    return Result<void>::success();
}

Result<void> NfcService::mfu_get_config_page(ApiInvocation& invocation) {
    // Returns a pointer INTO the page array — config data is page content,
    // so the firmware cast-points directly at the pages rather than copying.
    const std::uint32_t ptr = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t out_pp = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    invocation.set_result_u32(0);
    if(ptr == 0 || out_pp == 0) return Result<void>::success();
    auto type_byte = invocation.memory().read(GuestPtr{ptr + mfu_type_offset}, 1);
    if(!type_byte) return Result<void>::success();
    const std::uint32_t type = static_cast<std::uint32_t>(type_byte.value()[0]);
    if(type >= 12) return Result<void>::success();
    const std::uint32_t cfg = mfu_config_pages[type];
    if(cfg == 0) return Result<void>::success();
    (void)invocation.memory().write_u32(GuestPtr{out_pp}, ptr + mfu_pages_offset + cfg * 4u);
    invocation.set_result_u32(1);
    return Result<void>::success();
}

Result<void> NfcService::mfu_detect_protocol(ApiInvocation& invocation) {
    // SAK zero is the ultralight-family signature per iso14443-4 — the same
    // rule the scanner enrichment applies.
    const std::uint32_t data = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    std::uint32_t result = 0;
    if(data != 0) {
        auto sak = invocation.memory().read(GuestPtr{data + iso3a_sak_offset}, 1);
        if(sak && sak.value()[0] == std::byte{0}) result = 1;
    }
    invocation.set_result_u32(result);
    return Result<void>::success();
}

} // namespace narval
