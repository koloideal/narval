#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/furi_service.h>
#include <narval/services/nfc_service.h>
#include <narval/storage/virtual_filesystem.h>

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
        placement.name = name; // several handlers branch on the invoked symbol
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_TRUE(handler != nullptr);
        if(handler == nullptr) return 0xffffffffu;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }
};

// Reference CRC-16/ISO14443-A for cross-checking the emulator's framing.
std::uint16_t crc_ref(const std::vector<std::uint8_t>& data) {
    std::uint16_t crc = 0x6363;
    for(std::uint8_t byte : data) {
        crc ^= byte;
        for(int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0 ? (crc >> 1u) ^ 0x8408u : crc >> 1u;
        }
    }
    return crc;
}

} // namespace

TEST(NfcTxrxTest, ReadCommandAnswersCardMemoryWithValidCrc) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    // Inject a card with a 16-page ultralight image.
    std::vector<std::uint8_t> image;
    for(int i = 0; i < 64; ++i) image.push_back(static_cast<std::uint8_t>(i));
    nfc.notify_card_detected({0}, {0x04, 0xaa, 0xbb, 0xcc, 0xdd}, 0x0004, 0x08, image);

    // tx = READ page 2 (command 0x30, page 2).
    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {32});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {32});
    ASSERT_NE(tx, 0u);
    ASSERT_NE(rx, 0u);
    f.invoke("bit_buffer_append_byte", {tx, 0x30});
    f.invoke("bit_buffer_append_byte", {tx, 0x02});

    const std::uint32_t error = f.invoke("iso14443_3a_poller_txrx", {0, tx, rx, 1000});
    ASSERT_EQ(error, 0u); // Iso14443_3aErrorNone

    // Validate rx content through the shared handle table: 16 page bytes
    // starting at page 2, then a correct CRC-16 over them.
    auto buffer = f.handles.get<narval::FuriService::BitBufferObject>(rx);
    ASSERT_TRUE(buffer != nullptr);
    ASSERT_EQ(buffer->bytes.size(), 18u);
    for(int i = 0; i < 16; ++i) {
        // page 2..5 memory bytes: image[8..23] = values 8..23
        EXPECT_EQ(buffer->bytes[i], static_cast<std::uint8_t>(8 + i)) << "byte " << i;
    }
    std::vector<std::uint8_t> payload(buffer->bytes.begin(), buffer->bytes.begin() + 16);
    const std::uint16_t crc = crc_ref(payload);
    EXPECT_EQ(buffer->bytes[16], static_cast<std::uint8_t>(crc & 0xffu));
    EXPECT_EQ(buffer->bytes[17], static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
}

TEST(NfcTxrxTest, NoCardTimesOut) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc2"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {32});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {32});
    f.invoke("bit_buffer_append_byte", {tx, 0x30});
    f.invoke("bit_buffer_append_byte", {tx, 0x00});
    const std::uint32_t error = f.invoke("iso14443_3a_poller_txrx", {0, tx, rx, 1000});
    EXPECT_EQ(error, 7u); // timeout without a card in the field
}

TEST(NfcTxrxTest, UnknownCommandTimesOutLikeRealSilicon) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc3"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());
    std::vector<std::uint8_t> image(64, 0xaa);
    nfc.notify_card_detected({0}, {0x04, 1, 2, 3, 4}, 0x0004, 0x08, image);

    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {32});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {32});
    f.invoke("bit_buffer_append_byte", {tx, 0x60}); // GET_VERSION: not emulated
    const std::uint32_t error = f.invoke("iso14443_3a_poller_txrx", {0, tx, rx, 1000});
    EXPECT_EQ(error, 7u);
}
