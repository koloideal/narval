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

} // namespace narval
