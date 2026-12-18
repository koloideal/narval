#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/hardware/nfc_service.h>
#include <narval/storage/virtual_filesystem.h>

// Pure-data Mifare Classic surface: geometry helpers and data-model
// accessors over the MfClassicData struct in guest memory. Reference values
// come from lib/nfc/protocols/mf_classic/mf_classic.c in the firmware clone:
// Mini = 5 sectors/20 blocks, 1k = 16/64, 4k = 40/256; sectors 0..31 hold
// 4 blocks, sectors 32..39 hold 16.

namespace {

struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::GuestWorkQueue work_queue;
    narval::HandleTable handles;
    narval::ApiDispatcher dispatcher;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;

    Fixture() {
        (void)memory.map(
            narval::GuestPtr{0x30000000}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write,
            "stack");
        cpu.sp = 0x30000000;
    }

    std::uint32_t invoke(const char* name, std::initializer_list<std::uint32_t> args) {
        cpu.r = {0};
        std::size_t i = 0;
        for(std::uint32_t a : args) cpu.r[i++] = a;
        placement.name = name;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_TRUE(handler != nullptr);
        if(handler == nullptr) return 0xffffffffu;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }
};

struct ServiceFixture : Fixture {
    std::unique_ptr<narval::GuestHeap> heap;
    std::unique_ptr<narval::VirtualFilesystem> vfs;
    std::unique_ptr<narval::NfcService> nfc;

    ServiceFixture() {
        auto created = narval::GuestHeap::create(memory, narval::GuestPtr{0x20000000}, 256 * 1024);
        EXPECT_TRUE(created.has_value());
        heap = std::make_unique<narval::GuestHeap>(std::move(created.value()));
        vfs = std::make_unique<narval::VirtualFilesystem>(
            std::filesystem::temp_directory_path() / "narval-test-mfc");
        nfc = std::make_unique<narval::NfcService>(handles, *heap, *vfs, work_queue);
        EXPECT_TRUE(nfc->register_handlers(dispatcher).has_value());
    }
};

// Firmware struct offsets, mf_classic.h layout verified in nfc_service.cpp.
constexpr std::uint32_t type_offset = 4;
constexpr std::uint32_t read_mask_offset = 8;
constexpr std::uint32_t key_a_mask_offset = 40;
constexpr std::uint32_t key_b_mask_offset = 48;
constexpr std::uint32_t blocks_offset = 56;

} // namespace

TEST(NfcMfClassicTest, TotalSectorsAndBlocksPerType) {
    ServiceFixture f;
    // mf_classic.c:17-41 feature table.
    EXPECT_EQ(f.invoke("mf_classic_get_total_sectors_num", {0}), 5u);  // Mini
    EXPECT_EQ(f.invoke("mf_classic_get_total_sectors_num", {1}), 16u); // 1k
    EXPECT_EQ(f.invoke("mf_classic_get_total_sectors_num", {2}), 40u); // 4k
    EXPECT_EQ(f.invoke("mf_classic_get_total_sectors_num", {3}), 0u);  // invalid
    EXPECT_EQ(f.invoke("mf_classic_get_total_block_num", {0}), 20u);
    EXPECT_EQ(f.invoke("mf_classic_get_total_block_num", {1}), 64u);
    EXPECT_EQ(f.invoke("mf_classic_get_total_block_num", {2}), 256u);
    EXPECT_EQ(f.invoke("mf_classic_get_total_block_num", {7}), 0u);
}

TEST(NfcMfClassicTest, SectorGeometryMatchesFirmwareFormulas) {
    ServiceFixture f;
    // mf_classic.c:580-597: first block of sector — 4-block sectors below 32,
    // 16-block sectors from 32 on.
    EXPECT_EQ(f.invoke("mf_classic_get_first_block_num_of_sector", {0}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_get_first_block_num_of_sector", {1}), 4u);
    EXPECT_EQ(f.invoke("mf_classic_get_first_block_num_of_sector", {31}), 124u);
    EXPECT_EQ(f.invoke("mf_classic_get_first_block_num_of_sector", {32}), 128u);
    EXPECT_EQ(f.invoke("mf_classic_get_first_block_num_of_sector", {33}), 144u);
    EXPECT_EQ(f.invoke("mf_classic_get_first_block_num_of_sector", {39}), 240u);

    EXPECT_EQ(f.invoke("mf_classic_get_blocks_num_in_sector", {0}), 4u);
    EXPECT_EQ(f.invoke("mf_classic_get_blocks_num_in_sector", {31}), 4u);
    EXPECT_EQ(f.invoke("mf_classic_get_blocks_num_in_sector", {32}), 16u);
    EXPECT_EQ(f.invoke("mf_classic_get_blocks_num_in_sector", {39}), 16u);

    // mf_classic.c:395-407: trailer of sector.
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_sector", {0}), 3u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_sector", {1}), 7u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_sector", {31}), 127u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_sector", {32}), 143u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_sector", {39}), 255u);
}

TEST(NfcMfClassicTest, BlockGeometryMatchesFirmwareFormulas) {
    ServiceFixture f;
    // mf_classic.c:409-433: trailer-by-block and is_sector_trailer.
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_block", {0}), 3u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_block", {2}), 3u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_block", {127}), 127u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_block", {128}), 143u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_block", {129}), 143u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_num_by_block", {240}), 255u);

    EXPECT_EQ(f.invoke("mf_classic_is_sector_trailer", {3}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_sector_trailer", {0}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_is_sector_trailer", {127}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_sector_trailer", {128}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_is_sector_trailer", {143}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_sector_trailer", {255}), 1u);

    // mf_classic.c:452-464: sector by block.
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {0}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {3}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {4}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {127}), 31u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {128}), 32u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {143}), 32u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_by_block", {255}), 39u);
}

TEST(NfcMfClassicTest, AllocReturnsZeroedStructWithBaseDataPointer) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);
    // Word0 is the iso14443-3a base-data pointer, nonzero and in the heap.
    auto base = f.memory.read_u32(narval::GuestPtr{data});
    ASSERT_TRUE(base.has_value());
    EXPECT_NE(base.value(), 0u);
    EXPECT_GE(base.value(), 0x20000000u);
    // Type defaults to zeroed memory — MfClassicTypeMini == 0 — and all
    // masks are clear on a fresh object.
    auto type = f.memory.read_u32(narval::GuestPtr{data + type_offset});
    ASSERT_TRUE(type.has_value());
    EXPECT_EQ(type.value(), 0u);
    auto key_a = f.memory.read_u32(narval::GuestPtr{data + key_a_mask_offset});
    ASSERT_TRUE(key_a.has_value());
    EXPECT_EQ(key_a.value(), 0u);
    f.invoke("mf_classic_free", {data});
}

TEST(NfcMfClassicTest, BlockReadBitmaskRoundTripsThroughGuestMemory) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);

    // Fresh object: nothing read.
    EXPECT_EQ(f.invoke("mf_classic_is_block_read", {data, 5}), 0u);

    // Write a 16-byte source block into the guest heap and set_block_read
    // for a non-trailer block — full copy expected (mf_classic.c:568-578).
    auto src = f.heap->allocate_zeroed(1, 16);
    ASSERT_TRUE(src.has_value());
    std::vector<std::byte> payload(16);
    for(int i = 0; i < 16; ++i) payload[i] = static_cast<std::byte>(0xa0 + i);
    ASSERT_TRUE(f.memory.write(src.value(), payload).has_value());
    f.invoke("mf_classic_set_block_read", {data, 5, src.value().value});

    EXPECT_EQ(f.invoke("mf_classic_is_block_read", {data, 5}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_block_read", {data, 4}), 0u);

    // Full 16 bytes copied into the block array at offset 56 + 5*16.
    auto stored = f.memory.read(narval::GuestPtr{data + blocks_offset + 5 * 16}, 16);
    ASSERT_TRUE(stored.has_value());
    for(int i = 0; i < 16; ++i) {
        EXPECT_EQ(stored.value()[i], static_cast<std::byte>(0xa0 + i)) << "byte " << i;
    }
}

TEST(NfcMfClassicTest, SetBlockReadOnTrailerCopiesOnlyAccessBits) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);

    // Block 3 is the sector-0 trailer. Firmware copies only bytes 6..9
    // (access bits) because a partial read carries no valid keys.
    auto src = f.heap->allocate_zeroed(1, 16);
    ASSERT_TRUE(src.has_value());
    std::vector<std::byte> payload(16);
    for(int i = 0; i < 16; ++i) payload[i] = static_cast<std::byte>(0xb0 + i);
    ASSERT_TRUE(f.memory.write(src.value(), payload).has_value());
    f.invoke("mf_classic_set_block_read", {data, 3, src.value().value});

    EXPECT_EQ(f.invoke("mf_classic_is_block_read", {data, 3}), 1u);
    auto stored = f.memory.read(narval::GuestPtr{data + blocks_offset + 3 * 16}, 16);
    ASSERT_TRUE(stored.has_value());
    for(int i = 0; i < 16; ++i) {
        if(i >= 6 && i <= 9) {
            EXPECT_EQ(stored.value()[i], static_cast<std::byte>(0xb0 + i)) << "copied byte " << i;
        } else {
            EXPECT_EQ(stored.value()[i], std::byte{0}) << "untouched byte " << i;
        }
    }
}

TEST(NfcMfClassicTest, SetSectorTrailerReadSetsBothKeyMasks) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);

    auto src = f.heap->allocate_zeroed(1, 16);
    ASSERT_TRUE(src.has_value());
    std::vector<std::byte> payload(16, std::byte{0x5a});
    ASSERT_TRUE(f.memory.write(src.value(), payload).has_value());
    // Block 3 = sector 0 trailer: full copy plus both key bits for sector 0
    // (mf_classic.c:435-450).
    f.invoke("mf_classic_set_sector_trailer_read", {data, 3, src.value().value});

    EXPECT_EQ(f.invoke("mf_classic_is_block_read", {data, 3}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 0, 0}), 1u); // key A
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 0, 1}), 1u); // key B
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 1, 0}), 0u); // other sector
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 0, 2}), 0u); // invalid type

    auto stored = f.memory.read(narval::GuestPtr{data + blocks_offset + 3 * 16}, 16);
    ASSERT_TRUE(stored.has_value());
    for(int i = 0; i < 16; ++i) {
        EXPECT_EQ(stored.value()[i], std::byte{0x5a}) << "byte " << i;
    }
}

TEST(NfcMfClassicTest, KeyFoundBitsAbove32UseHighMaskWord) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);

    // 4k large-sector trailer: block 143 is sector 32's trailer — the key
    // masks are 64-bit and sector 32 lives in the high word.
    auto src = f.heap->allocate_zeroed(1, 16);
    ASSERT_TRUE(src.has_value());
    std::vector<std::byte> payload(16, std::byte{0x11});
    ASSERT_TRUE(f.memory.write(src.value(), payload).has_value());
    f.invoke("mf_classic_set_sector_trailer_read", {data, 143, src.value().value});

    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 32, 0}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 32, 1}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {data, 31, 0}), 0u);
    // Verify through raw memory too: high word of key_a_mask holds bit 0.
    auto hi = f.memory.read_u32(narval::GuestPtr{data + key_a_mask_offset + 4});
    ASSERT_TRUE(hi.has_value());
    EXPECT_EQ(hi.value() & 1u, 1u);
    auto hi_b = f.memory.read_u32(narval::GuestPtr{data + key_b_mask_offset + 4});
    ASSERT_TRUE(hi_b.has_value());
    EXPECT_EQ(hi_b.value() & 1u, 1u);
}

TEST(NfcMfClassicTest, GetSectorTrailerBySectorReturnsInteriorPointer) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);

    // mf_classic.c:422-429: direct pointer into the block array.
    EXPECT_EQ(
        f.invoke("mf_classic_get_sector_trailer_by_sector", {data, 0}),
        data + blocks_offset + 3 * 16);
    EXPECT_EQ(
        f.invoke("mf_classic_get_sector_trailer_by_sector", {data, 32}),
        data + blocks_offset + 143 * 16);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_by_sector", {data, 40}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_get_sector_trailer_by_sector", {0, 0}), 0u);
}

TEST(NfcMfClassicTest, UidFlowsThroughBaseData) {
    ServiceFixture f;
    const std::uint32_t data = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(data, 0u);

    // Write a uid into the base-data struct through the iso3a accessor, then
    // read it back through the mf_classic surface — firmware get_uid simply
    // delegates to iso14443_3a_get_uid (mf_classic.c:349-353).
    const std::uint32_t base = f.invoke("mf_classic_get_base_data", {data});
    ASSERT_NE(base, 0u);

    auto uid_src = f.heap->allocate_zeroed(1, 8);
    ASSERT_TRUE(uid_src.has_value());
    const std::vector<std::byte> uid{
        std::byte{0x04}, std::byte{0xde}, std::byte{0xad}, std::byte{0xbe}};
    ASSERT_TRUE(f.memory.write(uid_src.value(), uid).has_value());
    f.invoke("iso14443_3a_set_uid", {base, uid_src.value().value, 4});

    auto len_out = f.heap->allocate_zeroed(1, 4);
    ASSERT_TRUE(len_out.has_value());
    const std::uint32_t uid_ptr = f.invoke("mf_classic_get_uid", {data, len_out.value().value});
    EXPECT_EQ(uid_ptr, base); // uid sits at offset 0 of the base struct
    auto len = f.memory.read_u32(len_out.value());
    ASSERT_TRUE(len.has_value());
    EXPECT_EQ(len.value(), 4u);
    auto stored = f.memory.read(narval::GuestPtr{uid_ptr}, 4);
    ASSERT_TRUE(stored.has_value());
    for(int i = 0; i < 4; ++i) EXPECT_EQ(stored.value()[i], uid[i]);
}

TEST(NfcMfClassicTest, CopyDuplicatesDataButKeepsDestinationBasePointer) {
    ServiceFixture f;
    const std::uint32_t dest = f.invoke("mf_classic_alloc", {});
    const std::uint32_t src = f.invoke("mf_classic_alloc", {});
    ASSERT_NE(dest, 0u);
    ASSERT_NE(src, 0u);

    // Shape the source: type 4k, a key-found bit, block bytes.
    ASSERT_TRUE(f.memory.write_u32(narval::GuestPtr{src + type_offset}, 2).has_value());
    ASSERT_TRUE(
        f.memory.write_u32(narval::GuestPtr{src + key_a_mask_offset}, 0x5u).has_value());
    std::vector<std::byte> block_bytes(16, std::byte{0x77});
    ASSERT_TRUE(
        f.memory.write(narval::GuestPtr{src + blocks_offset}, block_bytes).has_value());
    ASSERT_TRUE(
        f.memory.write_u32(narval::GuestPtr{src + read_mask_offset}, 0x1u).has_value());

    const std::uint32_t dest_base_before = f.invoke("mf_classic_get_base_data", {dest});
    const std::uint32_t src_base = f.invoke("mf_classic_get_base_data", {src});
    ASSERT_NE(dest_base_before, 0u);
    ASSERT_NE(src_base, 0u);
    ASSERT_NE(dest_base_before, src_base);

    f.invoke("mf_classic_copy", {dest, src});

    // Destination keeps its own base-data object (mf_classic.c:71-86 copies
    // the struct body, never the pointer).
    EXPECT_EQ(f.invoke("mf_classic_get_base_data", {dest}), dest_base_before);

    // Type, masks and blocks arrive verbatim.
    auto type = f.memory.read_u32(narval::GuestPtr{dest + type_offset});
    ASSERT_TRUE(type.has_value());
    EXPECT_EQ(type.value(), 2u);
    auto key_a = f.memory.read_u32(narval::GuestPtr{dest + key_a_mask_offset});
    ASSERT_TRUE(key_a.has_value());
    EXPECT_EQ(key_a.value(), 0x5u);
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {dest, 0, 0}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {dest, 2, 0}), 1u);
    EXPECT_EQ(f.invoke("mf_classic_is_key_found", {dest, 1, 0}), 0u);
    EXPECT_EQ(f.invoke("mf_classic_is_block_read", {dest, 0}), 1u);
    auto copied = f.memory.read(narval::GuestPtr{dest + blocks_offset}, 16);
    ASSERT_TRUE(copied.has_value());
    for(int i = 0; i < 16; ++i) EXPECT_EQ(copied.value()[i], std::byte{0x77});
}
