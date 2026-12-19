#pragma once

// Nfc-module internals shared across the per-subsystem translation units.
// Original file order preserved so dependency direction resolves exactly
// like the pre-split monolith; anonymous-namespace linkage per module.

namespace narval {
namespace {

constexpr std::uint32_t nfc_protocol_invalid = 0xffffffffu;

// Iso14443_3aData field offsets inside the base-data block, shared by the
// iso3a and iso4a slices: uid[10] @0, uid_len @10, atqa[2] @11, sak @13.

constexpr std::uint32_t iso3a_uid_len_offset = 10;
constexpr std::uint32_t iso3a_atqa_offset = 11;
constexpr std::uint32_t iso3a_sak_offset = 13;
constexpr std::uint32_t iso3a_struct_size = 16; // 14 used, aligned allocation

template<typename T>
std::shared_ptr<T> object_from(HandleTable& handles, ApiInvocation& invocation) {
    return handles.get<T>(invocation.arg32(0).has_value() ? invocation.arg32(0).value() : 0);
}

// Rx frames are filled host-side without going through the bit_buffer API,
// so the bit/parity bookkeeping the crypto1 surface depends on must be
// maintained here. Parity bits of card responses are not exposed by the
// android transceive channel (the nfc controller validates and strips them
// in hardware) — the honest mirror is zeros; nested-auth parity collection
// is the one consumer that can observe this gap.

void fill_rx_bit_buffer(FuriService::BitBufferObject& rx, std::vector<std::uint8_t> content) {
    rx.bytes = std::move(content);
    rx.parity.assign(rx.bytes.size(), 0);
    rx.size_bits = rx.bytes.size() * 8;
}

// nfc_protocol_nodes parent chain, machine-verified against nfc_protocol.c:
// base rf layers have no parent, everything else chains to its carrier.
// Index by protocol enum: 0=3a 1=3b 2=4a 3=4b 4=15693 5=felica 6=ul 7=classic
// 8=plus 9=desfire 10=slix 11=st25tb 12=ntag4xx 13=type4tag.

constexpr std::int32_t nfc_protocol_parents[14] = {
    -1, -1, 0, 1, -1, -1, 0, 0, 2, 2, 4, -1, 2, 2,
};

// mf_ultralight_features table, mf_ultralight.c — total/config pages by
// MfUltralightType enum value (Origin=0 .. NTAGI2CPlus2K=11).

constexpr std::uint16_t mfu_total_pages[] = {16, 42, 48, 20, 41, 45, 135, 231, 231, 485, 236, 492};
constexpr std::uint16_t mfu_config_pages[] = {0, 0, 0, 16, 37, 41, 131, 227, 0, 0, 227, 227};

// Feature support bitmask per type, machine-extracted from the same firmware
// table — MfUltralightFeatureSupport bits: ReadVersion=1 ReadSignature=2
// ReadCounter=4 CheckTearingFlag=8 PasswordAuth=256 SingleCounter=2048.

constexpr std::uint32_t mfu_feature_sets[] = {
    0x00080, 0x02080, 0x08080, 0x003bf, 0x043bf, 0x05997,
    0x05997, 0x05997, 0x04411, 0x04411, 0x04553, 0x04553,
};

// MfUltralightData firmware layout in guest memory, computed per C layout
// rules from lib/nfc/protocols/mf_ultralight/mf_ultralight.h with the
// firmware's -fshort-enums (MfUltralightType = 1 byte): the byte-packed
// version/signature section needs no alignment padding, the counter union
// (u32 member) re-aligns to 4 at offset 48, and the trailing u16/u32 fields
// re-align after the byte-packed page array. sizeof = 2112, not the 2048
// a power-of-two guess would hand out — apps writing the last pages of an
// NTAG216 image reach the very end of the struct.

constexpr std::uint32_t mfu_iso3a_ptr_offset = 0;
constexpr std::uint32_t mfu_type_offset = 4;
constexpr std::uint32_t mfu_version_offset = 5;
constexpr std::uint32_t mfu_signature_offset = 13;
constexpr std::uint32_t mfu_counter_offset = 48;
constexpr std::uint32_t mfu_tearing_offset = 60;
constexpr std::uint32_t mfu_pages_offset = 63;
constexpr std::uint32_t mfu_pages_read_offset = 2104;
constexpr std::uint32_t mfu_pages_total_offset = 2106;
constexpr std::uint32_t mfu_struct_size = 2112;
constexpr std::uint32_t mfu_base_data_size = 64;
constexpr std::uint32_t mfu_max_pages = 510;

// MfUltralightError values (mf_ultralight.h).

constexpr std::uint32_t mfu_error_none = 0;
constexpr std::uint32_t mfu_error_not_present = 1;
constexpr std::uint32_t mfu_error_protocol = 2;
constexpr std::uint32_t mfu_error_timeout = 4;

// MfUltralightPollerEventType values (mf_ultralight_poller.h) — the two the
// read-path state machine emits. The event struct in guest memory: type as
// one byte @0 (-fshort-enums), data union pointer @4, sizeof 8. The union is
// 24 bytes (the auth context is the largest member); poller_mode and error
// are both single-byte enums at union offset 0.

constexpr std::uint32_t mfu_event_request_mode = 0;
constexpr std::uint32_t mfu_event_read_success = 4;
constexpr std::uint32_t mfu_event_read_failed = 5;
constexpr std::uint32_t mfu_event_request_write_data = 6;
constexpr std::uint32_t mfu_event_card_mismatch = 7;
constexpr std::uint32_t mfu_event_card_locked = 8;
constexpr std::uint32_t mfu_event_write_success = 9;
constexpr std::uint32_t mfu_event_write_fail = 10;
constexpr std::uint32_t mfu_event_block_size = 32;
constexpr std::uint32_t mfu_event_union_offset = 8;

// Ultralight command opcodes the txrx emulator/host engine speak.

constexpr std::uint8_t mfu_cmd_read = 0x30;
constexpr std::uint8_t mfu_cmd_get_version = 0x60;
constexpr std::uint8_t mfu_cmd_read_signature = 0x3c;
constexpr std::uint8_t mfu_cmd_read_counter = 0x39;
constexpr std::uint8_t mfu_cmd_check_tearing = 0x3e;
constexpr std::uint8_t mfu_cmd_pwd_auth = 0x1b;
constexpr std::uint8_t mfu_cmd_halt = 0x50;
constexpr std::uint8_t mfu_cmd_write_page = 0xa2;

// Type inference shared by the mf_ultralight_get_type_by_version API handler
// and the host read engine — exactly the firmware mf_ultralight.c branch
// structure: storage_size keys most branches, ntag-i2c keys off
// subtype/major/minor first.

inline std::uint32_t mfu_infer_type(
    std::uint8_t prod_subtype,
    std::uint8_t prod_ver_major,
    std::uint8_t prod_ver_minor,
    std::uint8_t storage_size) {
    if(storage_size == 0x0b || storage_size == 0x00) return 3;  // UL11
    if(storage_size == 0x0e) return 4;  // UL21
    if(storage_size == 0x0f) return 5;  // NTAG213
    if(storage_size == 0x11) return 6;  // NTAG215
    if(prod_subtype == 5 && prod_ver_major == 2) {
        if(prod_ver_minor == 1) {
            if(storage_size == 0x13) return 8;   // NTAGI2C1K
            if(storage_size == 0x15) return 9;   // NTAGI2C2K
        } else if(prod_ver_minor == 2) {
            if(storage_size == 0x13) return 10;  // NTAGI2CPlus1K
            if(storage_size == 0x15) return 11;  // NTAGI2CPlus2K
        }
    }
    if(storage_size == 0x13) return 7;  // NTAG216
    return 0;  // Origin
}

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

constexpr std::uint32_t mfc_type_offset = 4;
constexpr std::uint32_t mfc_block_read_mask_offset = 8;
constexpr std::uint32_t mfc_key_a_mask_offset = 40;
constexpr std::uint32_t mfc_key_b_mask_offset = 48;
constexpr std::uint32_t mfc_blocks_offset = 56;
constexpr std::uint32_t mfc_block_size = 16;
constexpr std::uint32_t mfc_struct_size = 4152;
constexpr std::uint32_t mfc_base_data_size = 64;

// MfClassicType enum values, mf_classic.h:57-63.

constexpr std::uint32_t mfc_type_mini = 0;
constexpr std::uint32_t mfc_type_1k = 1;
constexpr std::uint32_t mfc_type_4k = 2;
[[maybe_unused]] constexpr std::uint32_t mfc_type_num = 3;

// MfClassicKeyType enum values, mf_classic.h:79-82.

constexpr std::uint32_t mfc_key_type_a = 0;
constexpr std::uint32_t mfc_key_type_b = 1;

std::uint32_t mfc_arg(const ApiInvocation& invocation, std::size_t index) {
    auto value = invocation.arg32(index);
    return value.has_value() ? value.value() : 0;
}

// Pure geometry, one-to-one with mf_classic.c. Out-of-range inputs crash the
// firmware through furi_check; here they yield 0 because host-side geometry
// must not kill the runtime over a guest bug.

std::uint8_t mfc_sector_trailer_num_by_sector(std::uint8_t sector) {
    // mf_classic.c:395-407
    if(sector < 32) return static_cast<std::uint8_t>(sector * 4 + 3);
    if(sector < 40) return static_cast<std::uint8_t>(32 * 4 + (sector - 32) * 16 + 15);
    return 0;
}

std::uint8_t mfc_sector_trailer_num_by_block(std::uint8_t block) {
    // mf_classic.c:409-420
    return static_cast<std::uint8_t>(block < 128 ? (block | 0x03u) : (block | 0x0fu));
}

std::uint8_t mfc_first_block_num_of_sector(std::uint8_t sector) {
    // mf_classic.c:580-591
    if(sector < 32) return static_cast<std::uint8_t>(sector * 4);
    return static_cast<std::uint8_t>(32 * 4 + (sector - 32) * 16);
}

std::uint8_t mfc_sector_by_block(std::uint8_t block) {
    // mf_classic.c:452-464
    if(block < 128) return static_cast<std::uint8_t>((block | 0x03u) / 4);
    return static_cast<std::uint8_t>(32 + ((block | 0x0fu) - 32 * 4) / 16);
}

constexpr std::uint32_t iso3a_error_none = 0;
constexpr std::uint32_t iso3a_error_not_present = 1;
constexpr std::uint32_t iso3a_error_timeout = 7;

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

constexpr std::uint32_t crypto1_lf_poly_odd = 0x29CE5C;
constexpr std::uint32_t crypto1_lf_poly_even = 0x870804;

// FURI_BIT(x, n) — single-bit extraction.

inline std::uint32_t furi_bit(std::uint64_t x, std::uint32_t n) {
    return static_cast<std::uint32_t>((x >> n) & 1u);
}

// BEBIT(x, n) = FURI_BIT(x, n ^ 24) — big-endian bit order for word stepping.

inline std::uint32_t crypto1_bebit(std::uint32_t x, std::uint32_t n) {
    return furi_bit(x, n ^ 24u);
}

// nfc_util_even_parity8/32: firmware even_parity32 is literally
// __builtin_parity — XOR of all bits. even_parity8 is the inverted odd
// table, which algebraically is the same XOR fold over 8 bits.

inline std::uint8_t crypto1_even_parity8(std::uint8_t data) {
    return static_cast<std::uint8_t>(std::popcount(static_cast<unsigned int>(data)) & 1);
}

inline std::uint8_t crypto1_even_parity32(std::uint32_t data) {
    return static_cast<std::uint8_t>(std::popcount(data) & 1);
}

inline std::uint8_t crypto1_odd_parity8(std::uint8_t data) {
    return static_cast<std::uint8_t>(1u - crypto1_even_parity8(data));
}

// bit_lib_bytes_to_num_be: big-endian accumulate.

inline std::uint64_t crypto1_bytes_to_num_be(const std::uint8_t* src, std::size_t len) {
    std::uint64_t result = 0;
    while(len--) {
        result = (result << 8u) | *src;
        src++;
    }
    return result;
}

inline std::uint32_t crypto1_swapendian(std::uint32_t x) {
    x = ((x >> 8u) & 0xff00ffu) | ((x & 0xff00ffu) << 8u);
    return (x >> 16u) | (x << 16u);
}

inline std::uint32_t crypto1_filter(std::uint32_t in) {
    std::uint32_t out = 0;
    out = (0xf22c0u >> (in & 0xfu)) & 16u;
    out |= (0x6c9c0u >> ((in >> 4u) & 0xfu)) & 8u;
    out |= (0x3c8b0u >> ((in >> 8u) & 0xfu)) & 4u;
    out |= (0x1e458u >> ((in >> 12u) & 0xfu)) & 2u;
    out |= (0x0d938u >> ((in >> 16u) & 0xfu)) & 1u;
    return furi_bit(0xEC57E80A, out);
}

// Shared stepping primitives, operating directly on the state object so the
// exported handlers and the composite operations stay in lockstep — exactly
// like the firmware functions calling each other.

inline void crypto1_state_reset(NfcService::Crypto1Object& crypto) {
    crypto.odd = 0;
    crypto.even = 0;
}

inline void crypto1_state_init(NfcService::Crypto1Object& crypto, std::uint64_t key) {
    crypto.odd = 0;
    crypto.even = 0;
    for(int i = 47; i > 0; i -= 2) {
        crypto.odd = (crypto.odd << 1u) | furi_bit(key, static_cast<std::uint32_t>((i - 1) ^ 7));
        crypto.even = (crypto.even << 1u) | furi_bit(key, static_cast<std::uint32_t>(i ^ 7));
    }
}

inline std::uint8_t crypto1_state_bit(NfcService::Crypto1Object& crypto, std::uint8_t in, bool is_encrypted) {
    const std::uint8_t out = static_cast<std::uint8_t>(crypto1_filter(crypto.odd));
    std::uint32_t feed = out & (is_encrypted ? 1u : 0u);
    feed ^= in != 0 ? 1u : 0u;
    feed ^= crypto1_lf_poly_odd & crypto.odd;
    feed ^= crypto1_lf_poly_even & crypto.even;
    crypto.even = (crypto.even << 1u) | crypto1_even_parity32(feed);
    // FURI_SWAP(odd, even).
    std::swap(crypto.odd, crypto.even);
    return out;
}

inline std::uint8_t crypto1_state_byte(NfcService::Crypto1Object& crypto, std::uint8_t in, bool is_encrypted) {
    std::uint8_t out = 0;
    for(std::uint32_t i = 0; i < 8; ++i) {
        out = static_cast<std::uint8_t>(
            out | (crypto1_state_bit(crypto, static_cast<std::uint8_t>(furi_bit(in, i)), is_encrypted) << i));
    }
    return out;
}

inline std::uint32_t crypto1_state_word(NfcService::Crypto1Object& crypto, std::uint32_t in, bool is_encrypted) {
    std::uint32_t out = 0;
    for(std::uint32_t i = 0; i < 32; ++i) {
        out |= static_cast<std::uint32_t>(
                   crypto1_state_bit(crypto, static_cast<std::uint8_t>(crypto1_bebit(in, i)), is_encrypted))
               << (24u ^ i);
    }
    return out;
}

inline std::uint8_t crypto1_lfsr_rollback_bit(NfcService::Crypto1Object& crypto, std::uint32_t in, bool fb) {
    crypto.odd &= 0xffffffu;
    const std::uint32_t t = crypto.odd;
    crypto.odd = crypto.even;
    crypto.even = t;

    std::uint32_t out = crypto.even & 1u;
    crypto.even >>= 1u;
    out ^= crypto1_lf_poly_even & crypto.even;
    out ^= crypto1_lf_poly_odd & crypto.odd;
    out ^= in != 0 ? 1u : 0u;
    const std::uint8_t ret = static_cast<std::uint8_t>(crypto1_filter(crypto.odd));
    out ^= ret & (fb ? 1u : 0u);

    crypto.even |= static_cast<std::uint32_t>(crypto1_even_parity32(out)) << 23u;
    return ret;
}

inline std::uint32_t crypto1_state_rollback_word(NfcService::Crypto1Object& crypto, std::uint32_t in, bool fb) {
    std::uint32_t ret = 0;
    for(int i = 31; i >= 0; --i) {
        ret |= static_cast<std::uint32_t>(
                   crypto1_lfsr_rollback_bit(crypto, crypto1_bebit(in, static_cast<std::uint32_t>(i)), fb))
               << (24u ^ static_cast<std::uint32_t>(i));
    }
    return ret;
}

// iso14443_crc_calculate — bit-exact port including the type-A/B init and
// the inversion-on-B return rule.

inline std::uint16_t iso14443_crc_calculate_host(bool type_b, const std::uint8_t* data, std::size_t data_size) {
    std::uint16_t crc = type_b ? 0xffffu : 0x6363u;
    for(std::size_t i = 0; i < data_size; ++i) {
        std::uint8_t byte = data[i];
        byte = static_cast<std::uint8_t>(byte ^ static_cast<std::uint8_t>(crc & 0xffu));
        byte = static_cast<std::uint8_t>(byte ^ static_cast<std::uint8_t>(byte << 4u));
        crc = static_cast<std::uint16_t>(
            (crc >> 8u) ^ (static_cast<std::uint16_t>(byte) << 8u) ^
            (static_cast<std::uint16_t>(byte) << 3u) ^ (byte >> 4u));
    }
    return type_b ? static_cast<std::uint16_t>(~crc) : crc;
}

} // namespace
} // namespace narval
