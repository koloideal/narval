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
        placement.name = name;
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
        if(!bytes) return 0xffffffffu;
        return static_cast<std::uint32_t>(bytes.value()[0]) |
               (static_cast<std::uint32_t>(bytes.value()[1]) << 8u) |
               (static_cast<std::uint32_t>(bytes.value()[2]) << 16u) |
               (static_cast<std::uint32_t>(bytes.value()[3]) << 24u);
    }

    std::uint8_t read_u8(std::uint32_t addr) {
        auto bytes = memory.read(narval::GuestPtr{addr}, 1);
        if(!bytes) return 0xff;
        return static_cast<std::uint8_t>(bytes.value()[0]);
    }

    std::uint16_t read_u16(std::uint32_t addr) {
        auto bytes = memory.read(narval::GuestPtr{addr}, 2);
        if(!bytes) return 0xffff;
        return static_cast<std::uint16_t>(
            static_cast<std::uint32_t>(bytes.value()[0]) |
            (static_cast<std::uint32_t>(bytes.value()[1]) << 8u));
    }
};

struct World {
    Fixture f;
    std::unique_ptr<narval::GuestHeap> heap;
    std::unique_ptr<narval::VirtualFilesystem> vfs;
    std::unique_ptr<narval::FuriService> furi;
    std::unique_ptr<narval::NfcService> nfc;

    World() {
        auto heap_result = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 256 * 1024);
        EXPECT_TRUE(heap_result.has_value());
        heap = std::make_unique<narval::GuestHeap>(std::move(heap_result.value()));
        vfs = std::make_unique<narval::VirtualFilesystem>(std::filesystem::temp_directory_path() / "narval-test-mfu");
        furi = std::make_unique<narval::FuriService>(f.handles, *heap, f.work_queue);
        EXPECT_TRUE(furi->register_handlers(f.dispatcher).has_value());
        nfc = std::make_unique<narval::NfcService>(f.handles, *heap, *vfs, f.work_queue);
        EXPECT_TRUE(nfc->register_handlers(f.dispatcher).has_value());
    }
};

// NTAG213-shaped injection: 45 pages of incrementing test content, genuine
// version answer shape (storage byte 0x0f), fixed signature. Page content
// byte = page*4+byte so every page reads unambiguously.
void inject_ntag213(narval::NfcService& nfc) {
    std::vector<std::uint8_t> memory;
    const std::uint8_t uid[] = {0x04, 0xde, 0xad, 0xbe, 0xef, 0x42, 0x80};
    memory.push_back(uid[0]); memory.push_back(uid[1]); memory.push_back(uid[2]);
    memory.push_back(0x48);
    memory.push_back(uid[3]); memory.push_back(uid[4]);
    memory.push_back(uid[5]); memory.push_back(uid[6]);
    for(int page = 2; page < 45; ++page) {
        for(int byte = 0; byte < 4; ++byte) {
            memory.push_back(static_cast<std::uint8_t>((page * 4 + byte) & 0xff));
        }
    }
    const std::vector<std::uint8_t> version = {0x00, 0x04, 0x04, 0x02, 0x01, 0x00, 0x0f, 0x03};
    std::vector<std::uint8_t> signature(32);
    for(std::size_t i = 0; i < signature.size(); ++i) {
        signature[i] = static_cast<std::uint8_t>(0xa5 ^ i);
    }
    nfc.notify_card_detected(
        {0}, {0x04, 0xde, 0xad, 0xbe, 0xef, 0x42, 0x80}, 0x0044, 0x00,
        memory, version, signature);
}

constexpr std::uint32_t mfu_type_off = 4;
constexpr std::uint32_t mfu_version_off = 5;
constexpr std::uint32_t mfu_signature_off = 13;
constexpr std::uint32_t mfu_pages_off = 63;
constexpr std::uint32_t mfu_pages_read_off = 2104;
constexpr std::uint32_t mfu_pages_total_off = 2106;

} // namespace

TEST(NfcUltralightTest, SyncReadCardFillsStructExactly) {
    World w;
    inject_ntag213(*w.nfc);

    const std::uint32_t nfc_handle = w.f.invoke("nfc_alloc", {});
    ASSERT_NE(nfc_handle, 0u);
    const std::uint32_t data = w.f.invoke("mf_ultralight_alloc", {});
    ASSERT_NE(data, 0u);

    const std::uint32_t error = w.f.invoke("mf_ultralight_poller_sync_read_card", {nfc_handle, data, 0});
    EXPECT_EQ(error, 0u) << "MfUltralightErrorNone expected against the snapshot";

    // Type inference: version storage byte 0x0f is NTAG213 = type 5.
    EXPECT_EQ(w.f.read_u8(data + mfu_type_off), 5u);
    // Version bytes land verbatim at offset 5 — byte-packed, no alignment.
    const std::uint8_t want_version[8] = {0x00, 0x04, 0x04, 0x02, 0x01, 0x00, 0x0f, 0x03};
    for(int i = 0; i < 8; ++i) {
        EXPECT_EQ(w.f.read_u8(data + mfu_version_off + i), want_version[i]) << "version byte " << i;
    }
    for(int i = 0; i < 32; ++i) {
        EXPECT_EQ(w.f.read_u8(data + mfu_signature_off + i), static_cast<std::uint8_t>(0xa5 ^ i))
            << "signature byte " << i;
    }
    // Page 10 content: bytes 40..43 of the incrementing pattern.
    for(int i = 0; i < 4; ++i) {
        EXPECT_EQ(w.f.read_u8(data + mfu_pages_off + 10 * 4 + i), static_cast<std::uint8_t>(40 + i))
            << "page 10 byte " << i;
    }
    // NTAG213 is password-capable and the snapshot cannot authenticate
    // (pwd bytes are masked in any image), so the firmware-mirrored shape
    // hides the trailing pwd/pack pages: 45 total, 43 read.
    EXPECT_EQ(w.f.read_u16(data + mfu_pages_total_off), 45u);
    EXPECT_EQ(w.f.read_u16(data + mfu_pages_read_off), 43u);

    // The base-data block carries the activation identity.
    const std::uint32_t base = w.f.read_u32(data);
    ASSERT_NE(base, 0u);
    EXPECT_EQ(w.f.read_u8(base + 0), 0x04);
    EXPECT_EQ(w.f.read_u8(base + 1), 0xde);
    EXPECT_EQ(w.f.read_u8(base + 10), 7u);   // uid_len
    EXPECT_EQ(w.f.read_u8(base + 13), 0x00); // sak
}

TEST(NfcUltralightTest, SyncReadCardWithoutCardAnswersNotPresent) {
    World w;
    const std::uint32_t nfc_handle = w.f.invoke("nfc_alloc", {});
    const std::uint32_t data = w.f.invoke("mf_ultralight_alloc", {});
    const std::uint32_t error = w.f.invoke("mf_ultralight_poller_sync_read_card", {nfc_handle, data, 0});
    EXPECT_EQ(error, 1u) << "MfUltralightErrorNotPresent";
}

TEST(NfcUltralightTest, PollerLevelReadPageReturnsSixteenBytes) {
    World w;
    inject_ntag213(*w.nfc);
    const std::uint32_t out = 0x20005000;
    const std::uint32_t error = w.f.invoke("mf_ultralight_poller_read_page", {0, 8, out});
    EXPECT_EQ(error, 0u);
    // READ at page 8 answers pages 8..11 — bytes 32..47 of the image.
    for(int i = 0; i < 16; ++i) {
        EXPECT_EQ(w.f.read_u8(out + i), static_cast<std::uint8_t>(32 + i)) << "byte " << i;
    }
}

TEST(NfcUltralightTest, SyncReadVersionAndSignature) {
    World w;
    inject_ntag213(*w.nfc);
    const std::uint32_t out = 0x20005000;
    EXPECT_EQ(w.f.invoke("mf_ultralight_poller_sync_read_version", {0, out}), 0u);
    EXPECT_EQ(w.f.read_u8(out + 6), 0x0f); // storage byte identifies NTAG213
    EXPECT_EQ(w.f.invoke("mf_ultralight_poller_sync_read_signature", {0, out}), 0u);
    EXPECT_EQ(w.f.read_u8(out + 0), 0xa5);
    EXPECT_EQ(w.f.read_u8(out + 31), static_cast<std::uint8_t>(0xa5 ^ 31));
}

TEST(NfcUltralightTest, DataHelpersOverMaterializedStruct) {
    World w;
    inject_ntag213(*w.nfc);
    const std::uint32_t nfc_handle = w.f.invoke("nfc_alloc", {});
    const std::uint32_t data = w.f.invoke("mf_ultralight_alloc", {});
    ASSERT_EQ(w.f.invoke("mf_ultralight_poller_sync_read_card", {nfc_handle, data, 0}), 0u);

    // get_base_data chains to the struct's own base pointer.
    EXPECT_EQ(w.f.invoke("mf_ultralight_get_base_data", {data}), w.f.read_u32(data));

    // get_uid answers the base struct address and writes length.
    const std::uint32_t len_addr = 0x20005100;
    const std::uint32_t uid_ptr = w.f.invoke("mf_ultralight_get_uid", {data, len_addr});
    EXPECT_EQ(uid_ptr, w.f.read_u32(data));
    EXPECT_EQ(w.f.read_u32(len_addr), 7u);

    // is_all_data_read is false for the password-shaped snapshot read (43/45)
    EXPECT_EQ(w.f.invoke("mf_ultralight_is_all_data_read", {data}), 0u);

    // feature support set for NTAG213 is the firmware table row.
    EXPECT_EQ(w.f.invoke("mf_ultralight_get_feature_support_set", {5}), 0x5997u);
    EXPECT_EQ(w.f.invoke("mf_ultralight_support_feature", {0x5997, 0x100}), 1u);

    // copy preserves the destination's own base pointer while cloning content.
    const std::uint32_t dst = w.f.invoke("mf_ultralight_alloc", {});
    ASSERT_NE(dst, 0u);
    const std::uint32_t dst_base_before = w.f.read_u32(dst);
    w.f.invoke("mf_ultralight_copy", {dst, data});
    EXPECT_EQ(w.f.read_u32(dst), dst_base_before);
    EXPECT_EQ(w.f.read_u8(dst + mfu_type_off), 5u);
    EXPECT_EQ(w.f.read_u8(dst + mfu_pages_off + 8), static_cast<std::uint8_t>(2 * 4 + 0));
    // and the base content followed the copy.
    EXPECT_EQ(w.f.read_u8(dst_base_before + 1), 0xde);

    // reset zeroes everything but keeps the base allocation wired.
    w.f.invoke("mf_ultralight_reset", {dst});
    EXPECT_EQ(w.f.read_u32(dst), dst_base_before);
    EXPECT_EQ(w.f.read_u8(dst + mfu_type_off), 0u);
    EXPECT_EQ(w.f.read_u16(dst + mfu_pages_read_off), 0u);
}

TEST(NfcUltralightTest, AsyncPollerChainEmitsRequestModeThenReadSuccess) {
    World w;
    const std::uint32_t nfc_handle = w.f.invoke("nfc_alloc", {});
    ASSERT_NE(nfc_handle, 0u);
    const std::uint32_t poller = w.f.invoke("nfc_poller_alloc", {nfc_handle, 6});
    ASSERT_NE(poller, 0u);
    const std::uint32_t callback = 0x00041000;
    const std::uint32_t context = 0xc0ffee;
    w.f.invoke("nfc_poller_start", {poller, callback, context});

    inject_ntag213(*w.nfc);
    w.nfc->pump(w.f.memory, 100);

    // RequestMode emission: one work item invoking the app callback with the
    // NfcGenericEvent shape — protocol 6 in r0, inner instance r1, event
    // struct pointer r2, context r3.
    auto item = w.f.work_queue.pop();
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->function.value, callback);
    ASSERT_EQ(item->arg_count, 4u);
    EXPECT_EQ(item->args[0], 6u);
    EXPECT_NE(item->args[1], 0u);
    const std::uint32_t event_ptr = item->args[2];
    EXPECT_NE(event_ptr, 0u);
    EXPECT_EQ(item->args[3], context);

    // Event struct in guest memory: type RequestMode(0) at +0, union pointer
    // at +4; the union pre-fills poller_mode Read(0).
    EXPECT_EQ(w.f.read_u8(event_ptr), 0u);
    const std::uint32_t union_ptr = w.f.read_u32(event_ptr + 4);
    EXPECT_NE(union_ptr, 0u);
    EXPECT_EQ(w.f.read_u8(union_ptr), 0u);

    // nfc_poller_get_data hands out the poller-owned data object already.
    const std::uint32_t data = w.f.invoke("nfc_poller_get_data", {poller});
    ASSERT_NE(data, 0u);

    // Application answers Continue — the completion drives the host read.
    ASSERT_TRUE(item->result != nullptr);
    item->result->done = true;
    item->result->r0 = 0;
    w.nfc->pump(w.f.memory, 110);

    auto second = w.f.work_queue.pop();
    ASSERT_TRUE(second.has_value()) << "read-success emission expected after the host read";
    EXPECT_EQ(second->function.value, callback);
    const std::uint32_t event2 = second->args[2];
    EXPECT_EQ(w.f.read_u8(event2), 4u) << "MfUltralightPollerEventTypeReadSuccess";

    // The poller-owned data object now carries the full read.
    EXPECT_EQ(w.f.read_u8(data + mfu_type_off), 5u);
    EXPECT_EQ(w.f.read_u16(data + mfu_pages_total_off), 45u);
    EXPECT_EQ(w.f.read_u16(data + mfu_pages_read_off), 43u);
    EXPECT_EQ(w.f.read_u8(data + mfu_pages_off + 0), 0x04); // page 0 byte 0 = uid0
    EXPECT_EQ(w.f.read_u8(data + mfu_pages_off + 10 * 4 + 1), static_cast<std::uint8_t>(41));

    // Consuming the terminal answer returns the chain to idle; the next pump
    // past the cooldown re-activates with a fresh RequestMode.
    second->result->done = true;
    second->result->r0 = 0;
    w.nfc->pump(w.f.memory, 120);
    EXPECT_FALSE(w.f.work_queue.pop().has_value()) << "cooldown guards immediate re-emission";
    w.nfc->pump(w.f.memory, 500);
    auto third = w.f.work_queue.pop();
    ASSERT_TRUE(third.has_value()) << "continuous polling re-activates";
    EXPECT_EQ(w.f.read_u8(third->args[2]), 0u) << "fresh cycle starts at RequestMode again";
}

TEST(NfcUltralightTest, AsyncPollerWithoutCardStaysSilent) {
    World w;
    const std::uint32_t nfc_handle = w.f.invoke("nfc_alloc", {});
    const std::uint32_t poller = w.f.invoke("nfc_poller_alloc", {nfc_handle, 6});
    w.f.invoke("nfc_poller_start", {poller, 0x00041000, 0});
    w.nfc->pump(w.f.memory, 100);
    EXPECT_FALSE(w.f.work_queue.pop().has_value());
}
