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

    std::uint32_t read_u32(std::uint32_t addr) {
        auto bytes = memory.read(narval::GuestPtr{addr}, 4);
        EXPECT_TRUE(bytes.has_value());
        if(!bytes) return 0;
        return static_cast<std::uint32_t>(bytes.value()[0]) |
            (static_cast<std::uint32_t>(bytes.value()[1]) << 8) |
            (static_cast<std::uint32_t>(bytes.value()[2]) << 16) |
            (static_cast<std::uint32_t>(bytes.value()[3]) << 24);
    }

    std::uint8_t read_u8(std::uint32_t addr) {
        auto bytes = memory.read(narval::GuestPtr{addr}, 1);
        EXPECT_TRUE(bytes.has_value());
        return bytes ? static_cast<std::uint8_t>(bytes.value()[0]) : 0;
    }
};

} // namespace

TEST(NfcIso4aTest, SendBlockBridgesPayloadToIsoDep) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc4a"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    // desfire-class card: sak 0x20 = iso14443-4 capable.
    nfc.notify_card_detected({0}, {0x04, 0x11, 0x22, 0x33}, 0x0004, 0x20);

    std::vector<std::uint8_t> captured_tx;
    nfc.set_iso_dep_bridge([&captured_tx](const std::vector<std::uint8_t>& tx) {
        captured_tx = tx;
        return std::vector<std::uint8_t>{0x90, 0x00}; // card sw1/sw2 truth
    });

    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {64});
    ASSERT_NE(tx, 0u);
    ASSERT_NE(rx, 0u);
    // select-application-ish apdu payload: bytes go over as-is, no framing.
    f.invoke("bit_buffer_append_byte", {tx, 0x5a});
    f.invoke("bit_buffer_append_byte", {tx, 0x00});

    const std::uint32_t error = f.invoke("iso14443_4a_poller_send_block", {0, tx, rx});
    EXPECT_EQ(error, 0u); // Iso14443_4aErrorNone
    ASSERT_EQ(captured_tx.size(), 2u);
    EXPECT_EQ(captured_tx[0], 0x5a);
    EXPECT_EQ(captured_tx[1], 0x00);
    auto buffer = f.handles.get<narval::FuriService::BitBufferObject>(rx);
    ASSERT_TRUE(buffer != nullptr);
    ASSERT_EQ(buffer->bytes.size(), 2u);
    EXPECT_EQ(buffer->bytes[0], 0x90);
    EXPECT_EQ(buffer->bytes[1], 0x00);
}

TEST(NfcIso4aTest, SendBlockWithoutBridgeOrCardTimesOut) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc4a"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    const std::uint32_t tx = f.invoke("bit_buffer_alloc", {64});
    const std::uint32_t rx = f.invoke("bit_buffer_alloc", {64});
    f.invoke("bit_buffer_append_byte", {tx, 0x5a});

    // No card at all.
    EXPECT_EQ(f.invoke("iso14443_4a_poller_send_block", {0, tx, rx}), 3u);

    // Card present but no iso-dep transport — same honest timeout.
    nfc.notify_card_detected({0}, {0x04, 0x11}, 0x0004, 0x20);
    EXPECT_EQ(f.invoke("iso14443_4a_poller_send_block", {0, tx, rx}), 3u);

    // Bridge whose card stopped answering — empty response is a timeout,
    // never a fabricated empty-success.
    nfc.set_iso_dep_bridge([](const std::vector<std::uint8_t>&) {
        return std::vector<std::uint8_t>{};
    });
    EXPECT_EQ(f.invoke("iso14443_4a_poller_send_block", {0, tx, rx}), 3u);
}

TEST(NfcIso4aTest, ActivationMaterializesFirmwareLayout) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc4a"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    const std::vector<std::uint8_t> uid = {0x04, 0xaa, 0xbb, 0xcc};
    const std::vector<std::uint8_t> historical = {0x80, 0x77, 0xf1};
    nfc.notify_card_detected(
        {0}, uid, 0x0044, 0x20, {}, {}, {}, historical);

    const std::uint32_t nfc_obj = f.invoke("nfc_alloc", {});
    ASSERT_NE(nfc_obj, 0u);
    const std::uint32_t poller = f.invoke("nfc_poller_alloc", {nfc_obj, 2});
    ASSERT_NE(poller, 0u);
    f.invoke("nfc_poller_start", {poller, 0x10000800, 0xdead});
    nfc.pump(f.memory, 100);

    // The 4a data struct: nfc_poller_get_data hands out the struct pointer.
    const std::uint32_t data = f.invoke("nfc_poller_get_data", {poller});
    ASSERT_NE(data, 0u);

    // base-data pointer at struct offset zero references the embedded 3a
    // struct, which carries the activation uid/atqa/sak byte-packed.
    const std::uint32_t base = f.read_u32(data);
    ASSERT_NE(base, 0u);
    EXPECT_EQ(f.read_u8(base + 0), 0x04);
    EXPECT_EQ(f.read_u8(base + 1), 0xaa);
    EXPECT_EQ(f.read_u8(base + 2), 0xbb);
    EXPECT_EQ(f.read_u8(base + 3), 0xcc);
    EXPECT_EQ(f.read_u8(base + 10), 4u);    // uid_len
    EXPECT_EQ(f.read_u8(base + 11), 0x44);  // atqa low
    EXPECT_EQ(f.read_u8(base + 12), 0x00);  // atqa high
    EXPECT_EQ(f.read_u8(base + 13), 0x20);  // sak

    // The protocol event sits at +16 relative to the data struct (+32 from
    // the block base): type=Ready(1), data pointer into the zeroed error
    // union.
    const std::uint32_t event = data + 16;
    EXPECT_EQ(f.read_u32(event), 1u);
    const std::uint32_t error_ptr = f.read_u32(event + 4);
    ASSERT_NE(error_ptr, 0u);
    EXPECT_EQ(f.read_u32(error_ptr), 0u); // Iso14443_4aErrorNone

    // Historical bytes backing: count at data+32, bytes at data+36.
    EXPECT_EQ(f.read_u32(data + 32), 3u);
    EXPECT_EQ(f.read_u8(data + 36), 0x80);
    EXPECT_EQ(f.read_u8(data + 37), 0x77);
    EXPECT_EQ(f.read_u8(data + 38), 0xf1);
}

TEST(NfcIso4aTest, AccessorsFollowTheBaseDataChain) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc4a"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    const std::vector<std::uint8_t> uid = {0x04, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    nfc.notify_card_detected({0}, uid, 0x0044, 0x20, {}, {}, {}, {0xc1, 0x05});

    const std::uint32_t nfc_obj = f.invoke("nfc_alloc", {});
    const std::uint32_t poller = f.invoke("nfc_poller_alloc", {nfc_obj, 2});
    f.invoke("nfc_poller_start", {poller, 0x10000800, 0});
    nfc.pump(f.memory, 100);
    const std::uint32_t data = f.invoke("iso14443_4a_poller_get_data", {poller});
    ASSERT_NE(data, 0u);

    // get_base_data returns the 3a struct pointer stored at offset zero.
    const std::uint32_t base = f.invoke("iso14443_4a_get_base_data", {data});
    EXPECT_EQ(base, f.read_u32(data));

    // get_uid answers with the embedded uid array and writes the length.
    const std::uint32_t len_addr = 0x20001000;
    const std::uint32_t uid_ptr = f.invoke("iso14443_4a_get_uid", {data, len_addr});
    EXPECT_EQ(uid_ptr, base);
    EXPECT_EQ(f.read_u32(len_addr), 7u);
    for(std::size_t i = 0; i < uid.size(); ++i) {
        EXPECT_EQ(f.read_u8(uid_ptr + i), uid[i]) << "uid byte " << i;
    }

    // historical bytes accessor: pointer to backing, count through out-param.
    const std::uint32_t count_addr = 0x20001010;
    const std::uint32_t hb_ptr = f.invoke("iso14443_4a_get_historical_bytes", {data, count_addr});
    EXPECT_EQ(f.read_u32(count_addr), 2u);
    EXPECT_EQ(f.read_u8(hb_ptr), 0xc1);
    EXPECT_EQ(f.read_u8(hb_ptr + 1), 0x05);

    // set_uid rewrites the embedded 3a struct in place.
    const std::uint32_t new_uid_addr = 0x20001020;
    const std::vector<std::uint8_t> new_uid = {0x08, 0x77, 0x66, 0x55};
    for(std::size_t i = 0; i < new_uid.size(); ++i) {
        auto written = f.memory.write(
            narval::GuestPtr{static_cast<std::uint32_t>(new_uid_addr + i)},
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(&new_uid[i]), 1));
        ASSERT_TRUE(written.has_value());
    }
    EXPECT_EQ(f.invoke("iso14443_4a_set_uid", {data, new_uid_addr, 4}), 1u);
    EXPECT_EQ(f.read_u8(base + 10), 4u);
    EXPECT_EQ(f.read_u8(base + 1), 0x77);
}

TEST(NfcIso4aTest, ScannerReportEnrichesIso4aCapableSak) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-test-nfc4a"};
    narval::FuriService furi{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(furi.register_handlers(f.dispatcher).has_value());
    narval::NfcService nfc{f.handles, heap.value(), vfs, f.work_queue};
    ASSERT_TRUE(nfc.register_handlers(f.dispatcher).has_value());

    nfc.notify_card_detected({0}, {0x04, 0xaa}, 0x0004, 0x20);

    const std::uint32_t scanner = f.invoke("nfc_scanner_alloc", {});
    ASSERT_NE(scanner, 0u);
    f.invoke("nfc_scanner_start", {scanner, 0x10000800, 0});
    nfc.pump(f.memory, 100);

    // The scanner event sits in the work queue; the protocol array backing
    // it references must carry iso14443-3a (0) followed by iso14443-4a (2).
    auto item = f.work_queue.pop();
    ASSERT_TRUE(item.has_value());
    ASSERT_EQ(item->args.size(), 4u);
    EXPECT_EQ(item->args[1], 2u); // two protocols reported
    // Entries are single bytes — the firmware is built with -fshort-enums
    // and applications iterate the array with ldrb, computing the end as
    // base + num (verified in cepas_reader disassembly). Word-sized entries
    // hid iso14443-4a behind the zero high bytes of the first slot.
    const std::uint32_t array = item->args[2];
    EXPECT_EQ(f.read_u8(array), 0u);     // iso14443-3a first
    EXPECT_EQ(f.read_u8(array + 1), 2u); // iso14443-4a as the specific entry
}
