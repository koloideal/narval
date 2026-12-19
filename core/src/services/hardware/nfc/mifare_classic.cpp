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
Result<void> NfcService::mf_classic_data_alloc(ApiInvocation& invocation) {
    // Firmware mf_classic_alloc (mf_classic.c:59-63) mallocs the struct and
    // attaches an iso14443_3a base-data object as member0. Same shape here:
    // a zeroed container of exact firmware size whose first word points at a
    // zeroed base-data block.
    auto container = heap_->allocate_zeroed(1, mfc_struct_size);
    auto base = heap_->allocate_zeroed(1, mfc_base_data_size);
    if(!container || !base) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto written = invocation.memory().write_u32(container.value(), base.value().value);
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(container.value().value);
    return Result<void>::success();
}

Result<void> NfcService::mf_classic_data_free(ApiInvocation& invocation) {
    // Firmware mf_classic_free (mf_classic.c:65-70) releases the base-data
    // object and then the struct — both allocations die here, unlike the
    // shared ultralight path which only ever owned the container.
    auto ptr = invocation.arg32(0);
    if(ptr && ptr.value() != 0) {
        auto base = invocation.memory().read_u32(GuestPtr{ptr.value()});
        if(base && base.value() != 0) (void)heap_->free(GuestPtr{base.value()});
        (void)heap_->free(GuestPtr{ptr.value()});
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_total_sectors_num(ApiInvocation& invocation) {
    // mf_classic.c:385-388 — type is the only argument, in r0.
    const std::uint32_t type = mfc_arg(invocation, 0);
    std::uint32_t sectors = 0;
    if(type == mfc_type_mini) sectors = 5;
    else if(type == mfc_type_1k) sectors = 16;
    else if(type == mfc_type_4k) sectors = 40;
    invocation.set_result_u32(sectors);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_total_block_num(ApiInvocation& invocation) {
    // mf_classic.c:390-393
    const std::uint32_t type = mfc_arg(invocation, 0);
    std::uint32_t blocks = 0;
    if(type == mfc_type_mini) blocks = 20;
    else if(type == mfc_type_1k) blocks = 64;
    else if(type == mfc_type_4k) blocks = 256;
    invocation.set_result_u32(blocks);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_first_block_num_of_sector(ApiInvocation& invocation) {
    const std::uint8_t sector = static_cast<std::uint8_t>(mfc_arg(invocation, 0) & 0xffu);
    invocation.set_result_u32(sector < 40 ? mfc_first_block_num_of_sector(sector) : 0);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_blocks_num_in_sector(ApiInvocation& invocation) {
    // mf_classic.c:593-597
    const std::uint8_t sector = static_cast<std::uint8_t>(mfc_arg(invocation, 0) & 0xffu);
    invocation.set_result_u32(sector < 32 ? 4 : 16);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_sector_trailer_num_by_sector(ApiInvocation& invocation) {
    const std::uint8_t sector = static_cast<std::uint8_t>(mfc_arg(invocation, 0) & 0xffu);
    invocation.set_result_u32(mfc_sector_trailer_num_by_sector(sector));
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_sector_trailer_num_by_block(ApiInvocation& invocation) {
    const std::uint8_t block = static_cast<std::uint8_t>(mfc_arg(invocation, 0) & 0xffu);
    invocation.set_result_u32(mfc_sector_trailer_num_by_block(block));
    return Result<void>::success();
}

Result<void> NfcService::mfc_is_sector_trailer(ApiInvocation& invocation) {
    // mf_classic.c:431-433
    const std::uint8_t block = static_cast<std::uint8_t>(mfc_arg(invocation, 0) & 0xffu);
    invocation.set_result_u32(block == mfc_sector_trailer_num_by_block(block) ? 1 : 0);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_sector_by_block(ApiInvocation& invocation) {
    const std::uint8_t block = static_cast<std::uint8_t>(mfc_arg(invocation, 0) & 0xffu);
    invocation.set_result_u32(mfc_sector_by_block(block));
    return Result<void>::success();
}

Result<void> NfcService::mfc_is_key_found(ApiInvocation& invocation) {
    // mf_classic.c:497-513: tests bit sector_num of key_a_mask/key_b_mask.
    const std::uint32_t data = mfc_arg(invocation, 0);
    const std::uint32_t sector = mfc_arg(invocation, 1) & 0xffu;
    const std::uint32_t key_type = mfc_arg(invocation, 2);
    if(data == 0 || sector >= 64 ||
       (key_type != mfc_key_type_a && key_type != mfc_key_type_b)) {
        // Firmware leaves key_found false for any invalid key type.
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t offset = key_type == mfc_key_type_b ? mfc_key_b_mask_offset : mfc_key_a_mask_offset;
    const std::uint32_t word_offset = data + offset + (sector >= 32 ? 4u : 0u);
    auto word = invocation.memory().read_u32(GuestPtr{word_offset});
    if(!word) return Result<void>::failure(word.error());
    const std::uint32_t bit = (word.value() >> (sector % 32u)) & 1u;
    invocation.set_result_u32(bit);
    return Result<void>::success();
}

Result<void> NfcService::mfc_is_block_read(ApiInvocation& invocation) {
    // mf_classic.c:562-566: bit block_num%32 of block_read_mask[block_num/32].
    const std::uint32_t data = mfc_arg(invocation, 0);
    const std::uint32_t block = mfc_arg(invocation, 1) & 0xffu;
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t word_offset = data + mfc_block_read_mask_offset + (block / 32u) * 4u;
    auto word = invocation.memory().read_u32(GuestPtr{word_offset});
    if(!word) return Result<void>::failure(word.error());
    invocation.set_result_u32((word.value() >> (block % 32u)) & 1u);
    return Result<void>::success();
}

Result<void> NfcService::mfc_set_block_read(ApiInvocation& invocation) {
    // mf_classic.c:568-578 — third argument is a POINTER to the 16-byte
    // MfClassicBlock, not a boolean. For sector trailers only the access
    // bits (bytes 6..9) are copied, because a partially-read trailer does
    // not carry valid keys; data blocks copy whole. Then the read bit sets.
    const std::uint32_t data = mfc_arg(invocation, 0);
    const std::uint32_t block = mfc_arg(invocation, 1) & 0xffu;
    const std::uint32_t block_data = mfc_arg(invocation, 2);
    if(data == 0 || block_data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const bool trailer = static_cast<std::uint8_t>(block) == mfc_sector_trailer_num_by_block(static_cast<std::uint8_t>(block));
    const std::uint32_t copy_offset = trailer ? 6u : 0u;
    const std::uint32_t copy_size = trailer ? 4u : mfc_block_size;
    auto bytes = invocation.memory().read(GuestPtr{block_data + copy_offset}, copy_size);
    if(!bytes) return Result<void>::failure(bytes.error());
    const std::uint32_t dest = data + mfc_blocks_offset + block * mfc_block_size + copy_offset;
    auto written = invocation.memory().write(
        GuestPtr{dest}, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    const std::uint32_t mask_offset = data + mfc_block_read_mask_offset + (block / 32u) * 4u;
    auto word = invocation.memory().read_u32(GuestPtr{mask_offset});
    if(!word) return Result<void>::failure(word.error());
    written = invocation.memory().write_u32(GuestPtr{mask_offset}, word.value() | (1u << (block % 32u)));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::mfc_set_sector_trailer_read(ApiInvocation& invocation) {
    // mf_classic.c:435-450: full 16-byte trailer copy, then the block-read
    // bit plus BOTH key-found bits for the sector — a fully-read trailer
    // carries both keys by definition.
    const std::uint32_t data = mfc_arg(invocation, 0);
    const std::uint32_t block = mfc_arg(invocation, 1) & 0xffu;
    const std::uint32_t sec_tr = mfc_arg(invocation, 2);
    if(data == 0 || sec_tr == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto bytes = invocation.memory().read(GuestPtr{sec_tr}, mfc_block_size);
    if(!bytes) return Result<void>::failure(bytes.error());
    const std::uint32_t dest = data + mfc_blocks_offset + block * mfc_block_size;
    auto written = invocation.memory().write(
        GuestPtr{dest}, std::span<const std::byte>(bytes.value().data(), bytes.value().size()));
    if(!written) return Result<void>::failure(written.error());
    const std::uint32_t mask_offset = data + mfc_block_read_mask_offset + (block / 32u) * 4u;
    auto word = invocation.memory().read_u32(GuestPtr{mask_offset});
    if(!word) return Result<void>::failure(word.error());
    written = invocation.memory().write_u32(GuestPtr{mask_offset}, word.value() | (1u << (block % 32u)));
    if(!written) return Result<void>::failure(written.error());
    const std::uint32_t sector = mfc_sector_by_block(static_cast<std::uint8_t>(block));
    for(const std::uint32_t key_offset : {mfc_key_a_mask_offset, mfc_key_b_mask_offset}) {
        const std::uint32_t word_addr = data + key_offset + (sector >= 32 ? 4u : 0u);
        auto key_word = invocation.memory().read_u32(GuestPtr{word_addr});
        if(!key_word) return Result<void>::failure(key_word.error());
        written = invocation.memory().write_u32(
            GuestPtr{word_addr}, key_word.value() | (1u << (sector % 32u)));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_uid(ApiInvocation& invocation) {
    // mf_classic.c:349-353 delegates to iso14443_3a_get_uid over the base
    // data pointer at struct offset 0: returns the uid pointer (offset 0 of
    // the base struct, so the base pointer itself) and writes the length
    // byte through the size_t out-param.
    const std::uint32_t data = mfc_arg(invocation, 0);
    const std::uint32_t len_out = mfc_arg(invocation, 1);
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto base = invocation.memory().read_u32(GuestPtr{data});
    if(!base) return Result<void>::failure(base.error());
    if(base.value() == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto len_bytes = invocation.memory().read(GuestPtr{base.value() + iso3a_uid_len_offset}, 1);
    if(!len_bytes) return Result<void>::failure(len_bytes.error());
    if(len_out != 0) {
        auto written = invocation.memory().write_u32(
            GuestPtr{len_out}, static_cast<std::uint32_t>(len_bytes.value()[0]));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(base.value());
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_base_data(ApiInvocation& invocation) {
    // mf_classic.c:379-383 — returns the iso14443_3a_data member at offset 0.
    const std::uint32_t data = mfc_arg(invocation, 0);
    if(data == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto base = invocation.memory().read_u32(GuestPtr{data});
    if(!base) return Result<void>::failure(base.error());
    invocation.set_result_u32(base.value());
    return Result<void>::success();
}

Result<void> NfcService::mfc_get_sector_trailer_by_sector(ApiInvocation& invocation) {
    // mf_classic.c:422-429 — a direct pointer into the struct's block array,
    // no copying: (MfClassicSectorTrailer*)&data->block[trailer_block].
    const std::uint32_t data = mfc_arg(invocation, 0);
    const std::uint8_t sector = static_cast<std::uint8_t>(mfc_arg(invocation, 1) & 0xffu);
    if(data == 0 || sector >= 40) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    const std::uint32_t trailer_block = mfc_sector_trailer_num_by_sector(sector);
    invocation.set_result_u32(data + mfc_blocks_offset + trailer_block * mfc_block_size);
    return Result<void>::success();
}

Result<void> NfcService::mfc_copy(ApiInvocation& invocation) {
    // mf_classic.c:71-86 — first argument is the DESTINATION, second the
    // source. Firmware copies the iso14443_3a struct body (not the pointer:
    // the destination keeps its own base-data object), all blocks, the read
    // mask, the type and both key masks. Everything after offset 4 therefore
    // copies verbatim; offsets 0..3 must keep the destination's own base
    // pointer.
    const std::uint32_t dest = mfc_arg(invocation, 0);
    const std::uint32_t src = mfc_arg(invocation, 1);
    if(dest == 0 || src == 0) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    }
    auto body = invocation.memory().read(
        GuestPtr{src + mfc_type_offset}, mfc_struct_size - mfc_type_offset);
    if(!body) return Result<void>::failure(body.error());
    auto written = invocation.memory().write(
        GuestPtr{dest + mfc_type_offset},
        std::span<const std::byte>(body.value().data(), body.value().size()));
    if(!written) return Result<void>::failure(written.error());
    auto src_base = invocation.memory().read_u32(GuestPtr{src});
    if(!src_base) return Result<void>::failure(src_base.error());
    auto dest_base = invocation.memory().read_u32(GuestPtr{dest});
    if(!dest_base) return Result<void>::failure(dest_base.error());
    if(src_base.value() != 0 && dest_base.value() != 0) {
        auto iso = invocation.memory().read(GuestPtr{src_base.value()}, iso3a_struct_size);
        if(!iso) return Result<void>::failure(iso.error());
        written = invocation.memory().write(
            GuestPtr{dest_base.value()},
            std::span<const std::byte>(iso.value().data(), iso.value().size()));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(0);
    return Result<void>::success();
}

// ---- iso14443-3a live slice ---------------------------------------------
//
// Iso14443_3aData firmware layout (all byte members, no padding):
//   uid[10] @0, uid_len @10, atqa[2] @11, sak @13 — 14 bytes total.
// The struct is real guest memory because applications read fields directly
// rather than only through accessors.

// Field offsets live in the anonymous namespace above the Mifare Classic
// section — both slices share them.

// ============================================================================
// Sync operations — host compositions over the operation bridge. The crypto1
// handshake cannot cross a byte-oriented radio (encrypted parity, see the
// bridge comment in the header), so these sit at exactly the abstraction
// stock Android exposes natively. Error values per mf_classic.h: None=0
// NotPresent=1 Protocol=2 Auth=3 PartialRead=4 Timeout=5.
// ============================================================================

void NfcService::set_mf_classic_bridge(MfClassicBridge bridge) {
    mfc_bridge_ = std::move(bridge);
    mfc_bridge_set_ = true;
}

constexpr std::uint32_t mfc_error_none = 0;
constexpr std::uint32_t mfc_error_not_present = 1;
constexpr std::uint32_t mfc_error_protocol = 2;
constexpr std::uint32_t mfc_error_auth = 3;
constexpr std::uint32_t mfc_error_timeout = 5;

Result<void> NfcService::mfc_sync_detect_type(ApiInvocation& invocation) {
    // The firmware probes interactively (collect_nt at the geometrically
    // distinguishing blocks). Through an operation-level backing that probe
    // is impossible — but unnecessary: the sak the card itself presented at
    // activation is the same information standard high-level tooling uses.
    // sak 0x08 = 1k, 0x18 = 4k, 0x09 = mini. Plus-family saks stay honestly
    // indeterminate — their size does not live in the sak.
    const std::uint32_t out = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    if(!card_.present || card_.uid.empty()) {
        invocation.set_result_u32(mfc_error_not_present);
        return Result<void>::success();
    }
    std::uint32_t type = 0xff;
    if(card_.sak == 0x08) type = mfc_type_1k;
    if(card_.sak == 0x18) type = mfc_type_4k;
    if(card_.sak == 0x09) type = mfc_type_mini;
    if(type == 0xff) {
        invocation.set_result_u32(mfc_error_protocol);
        return Result<void>::success();
    }
    if(out != 0) {
        const std::byte byte[1] = {static_cast<std::byte>(type)};
        auto written = invocation.memory().write(GuestPtr{out}, std::span<const std::byte>(byte, 1));
        if(!written) return Result<void>::failure(written.error());
    }
    invocation.set_result_u32(mfc_error_none);
    return Result<void>::success();
}

Result<void> NfcService::mfc_sync_auth(ApiInvocation& invocation) {
    // MfClassicKey is a 6-byte composite passed by pointer. key_type A=0
    // B=1. The auth context out-argument carries attack-surface data
    // (nt/nr/at) that the operation-level backing physically cannot expose
    // — left untouched rather than fabricated.
    const std::uint32_t block_num = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t key_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t key_type = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    if(!card_.present || card_.uid.empty() || !mfc_bridge_set_ || !mfc_bridge_.auth) {
        invocation.set_result_u32(mfc_error_not_present);
        return Result<void>::success();
    }
    if(key_ptr == 0) {
        invocation.set_result_u32(mfc_error_protocol);
        return Result<void>::success();
    }
    auto key_bytes = invocation.memory().read(GuestPtr{key_ptr}, 6);
    if(!key_bytes) return Result<void>::failure(key_bytes.error());
    std::vector<std::uint8_t> key;
    for(std::size_t i = 0; i < 6; ++i) key.push_back(static_cast<std::uint8_t>(key_bytes.value()[i]));
    const std::uint8_t sector = mfc_sector_by_block(static_cast<std::uint8_t>(block_num & 0xffu));
    const bool ok = mfc_bridge_.auth(sector, static_cast<std::uint8_t>(key_type & 0xffu), key);
    invocation.set_result_u32(ok ? mfc_error_none : mfc_error_auth);
    return Result<void>::success();
}

Result<void> NfcService::mfc_sync_read_block(ApiInvocation& invocation) {
    // Firmware composition: auth for the sector containing the block, then
    // read, then halt. The halt is a connection-lifecycle detail the backing
    // owns; auth + read is the observable contract.
    const std::uint32_t block_num = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t key_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t key_type = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    const std::uint32_t out_ptr = invocation.arg32(4).has_value() ? invocation.arg32(4).value() : 0;
    if(!card_.present || card_.uid.empty() || !mfc_bridge_set_ || !mfc_bridge_.auth || !mfc_bridge_.read) {
        invocation.set_result_u32(mfc_error_not_present);
        return Result<void>::success();
    }
    if(key_ptr == 0 || out_ptr == 0) {
        invocation.set_result_u32(mfc_error_protocol);
        return Result<void>::success();
    }
    auto key_bytes = invocation.memory().read(GuestPtr{key_ptr}, 6);
    if(!key_bytes) return Result<void>::failure(key_bytes.error());
    std::vector<std::uint8_t> key;
    for(std::size_t i = 0; i < 6; ++i) key.push_back(static_cast<std::uint8_t>(key_bytes.value()[i]));
    const std::uint8_t sector = mfc_sector_by_block(static_cast<std::uint8_t>(block_num & 0xffu));
    if(!mfc_bridge_.auth(sector, static_cast<std::uint8_t>(key_type & 0xffu), key)) {
        invocation.set_result_u32(mfc_error_auth);
        return Result<void>::success();
    }
    std::vector<std::uint8_t> block = mfc_bridge_.read(static_cast<std::uint8_t>(block_num & 0xffu));
    if(block.size() < 16) {
        invocation.set_result_u32(mfc_error_timeout);
        return Result<void>::success();
    }
    std::byte bytes[16];
    for(std::size_t i = 0; i < 16; ++i) bytes[i] = static_cast<std::byte>(block[i]);
    auto written = invocation.memory().write(GuestPtr{out_ptr}, std::span<const std::byte>(bytes, 16));
    if(!written) return Result<void>::failure(written.error());
    invocation.set_result_u32(mfc_error_none);
    return Result<void>::success();
}

Result<void> NfcService::mfc_sync_write_block(ApiInvocation& invocation) {
    const std::uint32_t block_num = invocation.arg32(1).has_value() ? invocation.arg32(1).value() : 0;
    const std::uint32_t key_ptr = invocation.arg32(2).has_value() ? invocation.arg32(2).value() : 0;
    const std::uint32_t key_type = invocation.arg32(3).has_value() ? invocation.arg32(3).value() : 0;
    const std::uint32_t data_ptr = invocation.arg32(4).has_value() ? invocation.arg32(4).value() : 0;
    if(!card_.present || card_.uid.empty() || !mfc_bridge_set_ || !mfc_bridge_.auth || !mfc_bridge_.write) {
        invocation.set_result_u32(mfc_error_not_present);
        return Result<void>::success();
    }
    if(key_ptr == 0 || data_ptr == 0) {
        invocation.set_result_u32(mfc_error_protocol);
        return Result<void>::success();
    }
    auto key_bytes = invocation.memory().read(GuestPtr{key_ptr}, 6);
    if(!key_bytes) return Result<void>::failure(key_bytes.error());
    auto data_bytes = invocation.memory().read(GuestPtr{data_ptr}, 16);
    if(!data_bytes) return Result<void>::failure(data_bytes.error());
    std::vector<std::uint8_t> key;
    for(std::size_t i = 0; i < 6; ++i) key.push_back(static_cast<std::uint8_t>(key_bytes.value()[i]));
    std::vector<std::uint8_t> data;
    for(std::size_t i = 0; i < 16; ++i) data.push_back(static_cast<std::uint8_t>(data_bytes.value()[i]));
    const std::uint8_t sector = mfc_sector_by_block(static_cast<std::uint8_t>(block_num & 0xffu));
    if(!mfc_bridge_.auth(sector, static_cast<std::uint8_t>(key_type & 0xffu), key)) {
        invocation.set_result_u32(mfc_error_auth);
        return Result<void>::success();
    }
    const bool ok = mfc_bridge_.write(static_cast<std::uint8_t>(block_num & 0xffu), data);
    invocation.set_result_u32(ok ? mfc_error_none : mfc_error_timeout);
    return Result<void>::success();
}

} // namespace narval
