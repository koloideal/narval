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
Result<void> NfcService::crypto1_alloc(ApiInvocation& invocation) {
    invocation.set_result_u32(handles_->insert(std::make_shared<Crypto1Object>()));
    return Result<void>::success();
}

Result<void> NfcService::crypto1_free(ApiInvocation& invocation) {
    handles_->remove(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_reset(ApiInvocation& invocation) {
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    if(crypto) crypto1_state_reset(*crypto);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_init(ApiInvocation& invocation) {
    // ABI trap verified before implementation (see file header above): the
    // u64 key arrives in r2:r3 — r1 is unused padding from the even-pair
    // alignment rule, NOT the low key word.
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    if(crypto) {
        const std::uint32_t lo = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
        const std::uint32_t hi = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
        const std::uint64_t key = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32u);
        crypto1_state_init(*crypto, key);
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_bit(ApiInvocation& invocation) {
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t in = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t is_encrypted = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    invocation.set_result_u32(
        crypto ? crypto1_state_bit(*crypto, static_cast<std::uint8_t>(in), is_encrypted != 0) : 0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_byte(ApiInvocation& invocation) {
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t in = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t is_encrypted = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    invocation.set_result_u32(
        crypto ? crypto1_state_byte(*crypto, static_cast<std::uint8_t>(in), is_encrypted != 0) : 0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_word(ApiInvocation& invocation) {
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t in = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t is_encrypted = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    invocation.set_result_u32(crypto ? crypto1_state_word(*crypto, in, is_encrypted != 0) : 0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_prng_successor(ApiInvocation& invocation) {
    std::uint32_t x = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    std::uint32_t n = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    x = crypto1_swapendian(x);
    while(n--) {
        x = (x >> 1u) | (((x >> 16u) ^ (x >> 18u) ^ (x >> 19u) ^ (x >> 21u)) << 31u);
    }
    invocation.set_result_u32(crypto1_swapendian(x));
    return Result<void>::success();
}

Result<void> NfcService::crypto1_is_weak_prng_nonce(ApiInvocation& invocation) {
    const std::uint32_t nonce = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    bool weak = false;
    if(nonce != 0) {
        std::uint16_t x = static_cast<std::uint16_t>(nonce >> 16u);
        x = static_cast<std::uint16_t>(((x & 0xffu) << 8u) | (x >> 8u));
        for(int i = 0; i < 16; ++i) {
            x = static_cast<std::uint16_t>(
                (x >> 1u) | static_cast<std::uint16_t>((x ^ (x >> 2u) ^ (x >> 3u) ^ (x >> 5u)) << 15u));
        }
        x = static_cast<std::uint16_t>(((x & 0xffu) << 8u) | (x >> 8u));
        weak = x == static_cast<std::uint16_t>(nonce & 0xffffu);
    }
    invocation.set_result_u32(weak ? 1u : 0u);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_lfsr_rollback_word(ApiInvocation& invocation) {
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t in = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t fb = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    invocation.set_result_u32(crypto ? crypto1_state_rollback_word(*crypto, in, fb != 0) : 0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_nonce_matches_encrypted_parity_bits(ApiInvocation& invocation) {
    const std::uint32_t nt = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t ks = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t nt_par_enc = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const bool matches =
        (crypto1_even_parity8(static_cast<std::uint8_t>((nt >> 24u) & 0xffu)) ==
         static_cast<std::uint8_t>((((nt_par_enc >> 3u) & 1u) ^ furi_bit(ks, 16u)) & 1u)) &&
        (crypto1_even_parity8(static_cast<std::uint8_t>((nt >> 16u) & 0xffu)) ==
         static_cast<std::uint8_t>((((nt_par_enc >> 2u) & 1u) ^ furi_bit(ks, 8u)) & 1u)) &&
        (crypto1_even_parity8(static_cast<std::uint8_t>((nt >> 8u) & 0xffu)) ==
         static_cast<std::uint8_t>((((nt_par_enc >> 1u) & 1u) ^ furi_bit(ks, 0u)) & 1u));
    invocation.set_result_u32(matches ? 1u : 0u);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_decrypt_nt_enc(ApiInvocation& invocation) {
    // MfClassicKey by value: 6-byte composite passed as packed little-endian
    // words — bytes 0..3 in r2, bytes 4..5 in the low half of r3 (see the
    // file-header ABI note; verified by clang disassembly).
    const std::uint32_t cuid = invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0;
    const std::uint32_t nt_enc = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t word_lo = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t word_hi = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    std::uint8_t key_bytes[6];
    key_bytes[0] = static_cast<std::uint8_t>(word_lo & 0xffu);
    key_bytes[1] = static_cast<std::uint8_t>((word_lo >> 8u) & 0xffu);
    key_bytes[2] = static_cast<std::uint8_t>((word_lo >> 16u) & 0xffu);
    key_bytes[3] = static_cast<std::uint8_t>((word_lo >> 24u) & 0xffu);
    key_bytes[4] = static_cast<std::uint8_t>(word_hi & 0xffu);
    key_bytes[5] = static_cast<std::uint8_t>((word_hi >> 8u) & 0xffu);
    const std::uint64_t key = crypto1_bytes_to_num_be(key_bytes, 6);

    Crypto1Object temp;
    crypto1_state_init(temp, key);
    crypto1_state_word(temp, nt_enc ^ cuid, true);
    const std::uint32_t decrypted = nt_enc ^ crypto1_state_rollback_word(temp, nt_enc ^ cuid, true);
    invocation.set_result_u32(decrypted);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_decrypt(ApiInvocation& invocation) {
    // crypto1_decrypt(crypto, buff, out) — host-side BitBuffer objects carry
    // bit-resolution sizes, so the firmware sub-byte path (exactly 4 bits,
    // hardcoded in the firmware loop) is reachable for real.
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t buff_handle = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t out_handle = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    auto buff = handles_->get<FuriService::BitBufferObject>(buff_handle);
    auto out = handles_->get<FuriService::BitBufferObject>(out_handle);
    if(crypto && buff && out) {
        const std::size_t bits = buff->size_bits;
        out->size_bits = bits;
        const std::size_t out_bytes = (bits + 7) / 8;
        if(out_bytes <= out->capacity) {
            out->bytes.resize(out_bytes, 0);
            out->parity.assign(out_bytes, 0);
            if(bits < 8) {
                // Firmware hardcodes bits 0..3 here regardless of the exact
                // sub-byte count — ported as-is.
                std::uint8_t decrypted = 0;
                const std::uint8_t encrypted_byte = buff->bytes.empty() ? 0 : buff->bytes[0];
                for(std::uint32_t i = 0; i < 4; ++i) {
                    decrypted = static_cast<std::uint8_t>(
                        decrypted |
                        ((crypto1_state_bit(*crypto, 0, false) ^ furi_bit(encrypted_byte, i)) << i));
                }
                if(!out->bytes.empty()) out->bytes[0] = decrypted;
            } else {
                for(std::size_t i = 0; i < bits / 8 && i < buff->bytes.size(); ++i) {
                    out->bytes[i] = static_cast<std::uint8_t>(
                        crypto1_state_byte(*crypto, 0, false) ^ buff->bytes[i]);
                }
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_encrypt(ApiInvocation& invocation) {
    // crypto1_encrypt(crypto, keystream, buff, out) — keystream is a guest
    // memory pointer (or null), read byte-wise as the loop consumes it.
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t keystream_ptr = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t buff_handle = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t out_handle = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    auto buff = handles_->get<FuriService::BitBufferObject>(buff_handle);
    auto out = handles_->get<FuriService::BitBufferObject>(out_handle);
    if(crypto && buff && out) {
        const std::size_t bits = buff->size_bits;
        out->size_bits = bits;
        const std::size_t out_bytes = (bits + 7) / 8;
        if(out_bytes <= out->capacity) {
            out->bytes.resize(out_bytes, 0);
            out->parity.assign(out_bytes, 0);
            if(bits < 8) {
                std::uint8_t encrypted = 0;
                const std::uint8_t plain_byte = buff->bytes.empty() ? 0 : buff->bytes[0];
                for(std::size_t i = 0; i < bits; ++i) {
                    encrypted = static_cast<std::uint8_t>(
                        encrypted |
                        ((crypto1_state_bit(*crypto, 0, false) ^ furi_bit(plain_byte, static_cast<std::uint32_t>(i))) << i));
                }
                if(!out->bytes.empty()) out->bytes[0] = encrypted;
            } else {
                for(std::size_t i = 0; i < bits / 8 && i < buff->bytes.size(); ++i) {
                    std::uint8_t ks_byte = 0;
                    if(keystream_ptr != 0) {
                        auto ks = invocation.memory().read(GuestPtr{keystream_ptr + static_cast<std::uint32_t>(i)}, 1);
                        if(ks) ks_byte = static_cast<std::uint8_t>(ks.value()[0]);
                    }
                    const std::uint8_t encrypted = static_cast<std::uint8_t>(
                        crypto1_state_byte(*crypto, ks_byte, false) ^ buff->bytes[i]);
                    const std::uint8_t parity_bit = static_cast<std::uint8_t>(
                        (crypto1_filter(crypto->odd) ^ crypto1_odd_parity8(buff->bytes[i])) & 0x01u);
                    out->bytes[i] = encrypted;
                    out->parity[i] = parity_bit;
                }
            }
        }
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::crypto1_encrypt_reader_nonce(ApiInvocation& invocation) {
    // ABI (verified against the compiled firmware function, see file header):
    // r0=crypto, r2:r3=key with r1 unused, then cuid/nt/nr/out/is_nested
    // contiguously on the guest stack — arg32 indices 4..8.
    auto crypto = object_from<Crypto1Object>(*handles_, invocation);
    const std::uint32_t key_lo = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t key_hi = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    const std::uint64_t key = static_cast<std::uint64_t>(key_lo) | (static_cast<std::uint64_t>(key_hi) << 32u);
    const std::uint32_t cuid = invocation.arg32(4).has_value() ? invocation.arg32(4).value() : 0;
    const std::uint32_t nt_ptr = invocation.arg32(5).has_value() ? invocation.arg32(5).value() : 0;
    const std::uint32_t nr_ptr = invocation.arg32(6).has_value() ? invocation.arg32(6).value() : 0;
    const std::uint32_t out_handle = invocation.arg32(7).has_value() ? invocation.arg32(7).value() : 0;
    const std::uint32_t is_nested = invocation.arg32(8).has_value() ? invocation.arg32(8).value() : 0;

    auto out = handles_->get<FuriService::BitBufferObject>(out_handle);
    if(!crypto || !out || nt_ptr == 0 || nr_ptr == 0 || out->capacity < 8) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto nt_raw = invocation.memory().read(GuestPtr{nt_ptr}, 4);
    if(!nt_raw) return Result<void>::failure(nt_raw.error());
    auto nr_raw = invocation.memory().read(GuestPtr{nr_ptr}, 4);
    if(!nr_raw) return Result<void>::failure(nr_raw.error());

    // bit_buffer_set_size_bytes(out, 8).
    out->size_bits = 64;
    out->bytes.resize(8, 0);
    out->parity.assign(8, 0);

    std::uint8_t nt_bytes[4] = {
        static_cast<std::uint8_t>(nt_raw.value()[0]),
        static_cast<std::uint8_t>(nt_raw.value()[1]),
        static_cast<std::uint8_t>(nt_raw.value()[2]),
        static_cast<std::uint8_t>(nt_raw.value()[3]),
    };
    std::uint8_t nr[4] = {
        static_cast<std::uint8_t>(nr_raw.value()[0]),
        static_cast<std::uint8_t>(nr_raw.value()[1]),
        static_cast<std::uint8_t>(nr_raw.value()[2]),
        static_cast<std::uint8_t>(nr_raw.value()[3]),
    };
    std::uint32_t nt_num = static_cast<std::uint32_t>(crypto1_bytes_to_num_be(nt_bytes, 4));

    crypto1_state_init(*crypto, key);
    if(is_nested != 0) {
        nt_num = crypto1_state_word(*crypto, nt_num ^ cuid, true) ^ nt_num;
    } else {
        crypto1_state_word(*crypto, nt_num ^ cuid, false);
    }

    for(std::size_t i = 0; i < 4; ++i) {
        const std::uint8_t byte = static_cast<std::uint8_t>(crypto1_state_byte(*crypto, nr[i], false) ^ nr[i]);
        const std::uint8_t parity_bit = static_cast<std::uint8_t>(
            (crypto1_filter(crypto->odd) ^ crypto1_odd_parity8(nr[i])) & 0x01u);
        out->bytes[i] = byte;
        out->parity[i] = parity_bit;
        // The firmware writes the encrypted byte back into nr in place.
        nr[i] = byte;
    }

    // crypto1_prng_successor inline expansion, exactly the exported math.
    auto prng_successor = [](std::uint32_t x, std::uint32_t n) {
        x = crypto1_swapendian(x);
        while(n--) {
            x = (x >> 1u) | (((x >> 16u) ^ (x >> 18u) ^ (x >> 19u) ^ (x >> 21u)) << 31u);
        }
        return crypto1_swapendian(x);
    };
    nt_num = prng_successor(nt_num, 32);
    for(std::size_t i = 4; i < 8; ++i) {
        nt_num = prng_successor(nt_num, 8);
        const std::uint8_t byte = static_cast<std::uint8_t>(
            crypto1_state_byte(*crypto, 0, false) ^ static_cast<std::uint8_t>(nt_num));
        const std::uint8_t parity_bit = static_cast<std::uint8_t>(
            (crypto1_filter(crypto->odd) ^ crypto1_odd_parity8(static_cast<std::uint8_t>(nt_num))) & 0x01u);
        out->bytes[i] = byte;
        out->parity[i] = parity_bit;
    }

    // nr writeback: the firmware mutates the caller's array in place.
    std::vector<std::byte> nr_write(4);
    for(std::size_t i = 0; i < 4; ++i) nr_write[i] = static_cast<std::byte>(nr[i]);
    (void)invocation.memory().write(GuestPtr{nr_ptr}, nr_write);
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ============================================================================
// Pure-math helper exports on the auth path — nfc_util parity, iso14443 crc,
// bit_lib conversion. Bit-exact ports of lib/nfc/helpers/nfc_util.c,
// lib/nfc/helpers/iso14443_crc.c and lib/bit_lib/bit_lib.c.
// ============================================================================

} // namespace narval
