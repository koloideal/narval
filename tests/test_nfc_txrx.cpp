#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/hardware/nfc_service.h>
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

    // Standard-frame entry: exactly the 16 payload bytes, no crc — the
    // radio layer validates checksums and firmware guests reject frames
    // longer than sizeof(MfUltralightPageReadCommandData) as protocol errors.
    const std::uint32_t error = f.invoke("iso14443_3a_poller_send_standard_frame", {0, tx, rx, 1000});
    ASSERT_EQ(error, 0u); // Iso14443_3aErrorNone
    auto buffer = f.handles.get<narval::FuriService::BitBufferObject>(rx);
    ASSERT_TRUE(buffer != nullptr);
    ASSERT_EQ(buffer->bytes.size(), 16u);
    for(int i = 0; i < 16; ++i) {
        // page 2..5 memory bytes: image[8..23] = values 8..23
        EXPECT_EQ(buffer->bytes[i], static_cast<std::uint8_t>(8 + i)) << "byte " << i;
    }

    // Raw txrx entry: same payload plus a correct crc appendix, because raw
    // callers trim and check it themselves (iso14443_crc_check/trim imports).
    const std::uint32_t rx_raw = f.invoke("bit_buffer_alloc", {32});
    ASSERT_NE(rx_raw, 0u);
    const std::uint32_t error_raw = f.invoke("iso14443_3a_poller_txrx", {0, tx, rx_raw, 1000});
    ASSERT_EQ(error_raw, 0u);
    auto raw_buffer = f.handles.get<narval::FuriService::BitBufferObject>(rx_raw);
    ASSERT_TRUE(raw_buffer != nullptr);
    ASSERT_EQ(raw_buffer->bytes.size(), 18u);
    std::vector<std::uint8_t> payload(raw_buffer->bytes.begin(), raw_buffer->bytes.begin() + 16);
    const std::uint16_t crc = crc_ref(payload);
    EXPECT_EQ(raw_buffer->bytes[16], static_cast<std::uint8_t>(crc & 0xffu));
    EXPECT_EQ(raw_buffer->bytes[17], static_cast<std::uint8_t>((crc >> 8u) & 0xffu));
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


TEST(NfcTxrxTest, WriteCommandMutatesCardImageAndReadsBack) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc-write"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    // 45-page NTAG213 image, zeroed user memory.
    std::vector<std::uint8_t> image(45 * 4, 0);
    nfc.notify_card_detected({0}, {0x04, 0xaa, 0xbb, 0xcc, 0xdd}, 0x0004, 0x08, image);

    // WRITE page 5 = de ad be ef through the standard frame entry.
    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {32});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {32});
    ASSERT_NE(tx, 0u);
    f.invoke("bit_buffer_append_byte", {tx, 0xa2});
    f.invoke("bit_buffer_append_byte", {tx, 0x05});
    f.invoke("bit_buffer_append_byte", {tx, 0xde});
    f.invoke("bit_buffer_append_byte", {tx, 0xad});
    f.invoke("bit_buffer_append_byte", {tx, 0xbe});
    f.invoke("bit_buffer_append_byte", {tx, 0xef});
    const std::uint32_t error = f.invoke("iso14443_3a_poller_send_standard_frame", {0, tx, rx, 1000});
    ASSERT_EQ(error, 0u);

    // Read back page 5 — the mutation must be visible, byte-exact.
    const std::uint32_t tx2 = f.invoke("bit_buffer_alloc", {32});
    const std::uint32_t rx2 = f.invoke("bit_buffer_alloc", {32});
    f.invoke("bit_buffer_append_byte", {tx2, 0x30});
    f.invoke("bit_buffer_append_byte", {tx2, 0x05});
    const std::uint32_t error2 = f.invoke("iso14443_3a_poller_send_standard_frame", {0, tx2, rx2, 1000});
    ASSERT_EQ(error2, 0u);
    auto buffer = f.handles.get<narval::FuriService::BitBufferObject>(rx2);
    ASSERT_TRUE(buffer != nullptr);
    ASSERT_EQ(buffer->bytes.size(), 16u);
    EXPECT_EQ(buffer->bytes[0], 0xde);
    EXPECT_EQ(buffer->bytes[1], 0xad);
    EXPECT_EQ(buffer->bytes[2], 0xbe);
    EXPECT_EQ(buffer->bytes[3], 0xef);
}

TEST(NfcTxrxTest, WriteToUidPagesTimesOut) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc-uidwrite"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    std::vector<std::uint8_t> image(45 * 4, 0);
    nfc.notify_card_detected({0}, {0x04, 0xaa, 0xbb, 0xcc, 0xdd}, 0x0004, 0x08, image);

    // WRITE page 0 (uid) — real silicon refuses: honest timeout.
    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {32});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {32});
    f.invoke("bit_buffer_append_byte", {tx, 0xa2});
    f.invoke("bit_buffer_append_byte", {tx, 0x00});
    f.invoke("bit_buffer_append_byte", {tx, 0x01});
    f.invoke("bit_buffer_append_byte", {tx, 0x02});
    f.invoke("bit_buffer_append_byte", {tx, 0x03});
    f.invoke("bit_buffer_append_byte", {tx, 0x04});
    const std::uint32_t error = f.invoke("iso14443_3a_poller_send_standard_frame", {0, tx, rx, 1000});
    EXPECT_NE(error, 0u);
}
