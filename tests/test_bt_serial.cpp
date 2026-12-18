#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/hardware/bt_service.h>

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

    void write_bytes(std::uint32_t addr, const std::vector<std::uint8_t>& bytes) {
        std::vector<std::byte> raw(bytes.size());
        for(std::size_t i = 0; i < bytes.size(); ++i) raw[i] = static_cast<std::byte>(bytes[i]);
        auto written = memory.write(narval::GuestPtr{addr}, std::span<const std::byte>(raw.data(), raw.size()));
        ASSERT_TRUE(written.has_value());
    }
};

class FakeBridge : public narval::BtService::BleSerialBridge {
public:
    void start_advertising() override { advertising_starts += 1; }
    void stop_advertising() override { advertising_stops += 1; }
    bool send_indication(const std::vector<std::uint8_t>& chunk) override {
        indications.push_back(chunk);
        return true;
    }
    void update_flow_credit(std::uint32_t bytes) override { credits.push_back(bytes); }
    void set_rpc_active(bool active) override { rpc_active = active; }
    void disconnect() override { disconnects += 1; }

    int advertising_starts = 0;
    int advertising_stops = 0;
    int disconnects = 0;
    bool rpc_active = false;
    std::vector<std::vector<std::uint8_t>> indications;
    std::vector<std::uint32_t> credits;
};

struct World {
    Fixture f;
    std::unique_ptr<narval::GuestHeap> heap_owner;
    std::unique_ptr<narval::BtService> bt;
    std::shared_ptr<FakeBridge> bridge = std::make_shared<FakeBridge>();

    World() {
        auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
        EXPECT_TRUE(heap.has_value());
        heap_owner = std::make_unique<narval::GuestHeap>(std::move(heap.value()));
        bt = std::make_unique<narval::BtService>(f.handles, *heap_owner, f.work_queue);
        EXPECT_TRUE(bt->register_handlers(f.dispatcher).has_value());
        bt->set_bridge(bridge);
    }
};

} // namespace

TEST(BtSerialTest, SetCallbacksArmsCreditAndPublishesBigEndianSize) {
    World w;
    const std::uint32_t svc = w.f.invoke("ble_svc_serial_start", {});
    ASSERT_NE(svc, 0u);
    EXPECT_EQ(w.bridge->advertising_starts, 1);

    // (svc, buff_size, callback, context) — verified against serial_service.h.
    w.f.invoke("ble_svc_serial_set_callbacks", {svc, 256, 0x10000800, 0xbeaf});
    ASSERT_EQ(w.bridge->credits.size(), 1u);
    EXPECT_EQ(w.bridge->credits[0], 256u);
}

TEST(BtSerialTest, RxInjectionMaterializesCallbackWithFirmwareAbi) {
    World w;
    const std::uint32_t svc = w.f.invoke("ble_svc_serial_start", {});
    w.f.invoke("ble_svc_serial_set_callbacks", {svc, 256, 0x10000800, 0xbeaf});

    w.bt->notify_serial_rx({0x01, 0x02, 0x03, 0x04, 0x05});
    w.bt->pump(w.f.memory, 100);

    auto item = w.f.work_queue.pop();
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->function.value, 0x10000800u);
    ASSERT_EQ(item->arg_count, 4u);
    // Composite SerialServiceEvent: type in r0, payload pointer marker in r1,
    // size in r2, context in r3 — verified against serial_service.h layout.
    EXPECT_EQ(item->args[0], 0u); // DataReceived
    EXPECT_EQ(item->args[1], narval::GuestWorkItem::payload_arg_marker);
    EXPECT_EQ(item->args[2], 5u);
    EXPECT_EQ(item->args[3], 0xbeafu);
    ASSERT_EQ(item->stack_payload.size(), 5u);
    EXPECT_EQ(static_cast<std::uint8_t>(item->stack_payload[0]), 0x01);
    EXPECT_EQ(static_cast<std::uint8_t>(item->stack_payload[4]), 0x05);
}

TEST(BtSerialTest, CreditIsDecrementOnlyAndRefillArmsAtZero) {
    World w;
    const std::uint32_t svc = w.f.invoke("ble_svc_serial_start", {});
    w.f.invoke("ble_svc_serial_set_callbacks", {svc, 10, 0x10000800, 0});
    EXPECT_EQ(w.bridge->credits.size(), 1u); // initial grant

    // First rx of 4 bytes: credit 10 -> 6, no republication.
    w.bt->notify_serial_rx({1, 2, 3, 4});
    w.bt->pump(w.f.memory, 100);
    w.f.work_queue.pop();

    // Early notify_buffer_is_empty is a no-op: credit not exhausted.
    w.f.invoke("ble_svc_serial_notify_buffer_is_empty", {svc});
    EXPECT_EQ(w.bridge->credits.size(), 1u);

    // Drain the remaining 6: credit hits exactly zero.
    w.bt->notify_serial_rx({1, 2, 3, 4, 5, 6});
    w.bt->pump(w.f.memory, 101);
    w.f.work_queue.pop();

    // Now the refill arms: full buff_size republished.
    w.f.invoke("ble_svc_serial_notify_buffer_is_empty", {svc});
    ASSERT_EQ(w.bridge->credits.size(), 2u);
    EXPECT_EQ(w.bridge->credits[1], 10u);
}

TEST(BtSerialTest, TxFragmentsByMtuAndReadsGuestMemory) {
    World w;
    const std::uint32_t svc = w.f.invoke("ble_svc_serial_start", {});
    w.bt->notify_central_connected(64); // mtu 64 -> 61-byte chunks

    // 130 bytes in guest memory -> three chunks: 61 + 61 + 8.
    std::vector<std::uint8_t> payload(130);
    for(std::size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<std::uint8_t>(i);
    w.f.write_bytes(0x20004000, payload);

    EXPECT_EQ(w.f.invoke("ble_svc_serial_update_tx", {svc, 0x20004000, 130}), 1u);
    ASSERT_EQ(w.bridge->indications.size(), 3u);
    EXPECT_EQ(w.bridge->indications[0].size(), 61u);
    EXPECT_EQ(w.bridge->indications[1].size(), 61u);
    EXPECT_EQ(w.bridge->indications[2].size(), 8u);
    EXPECT_EQ(w.bridge->indications[0][0], 0x00);
    EXPECT_EQ(w.bridge->indications[0][60], 60);
    EXPECT_EQ(w.bridge->indications[2][7], 129);
}

TEST(BtSerialTest, TxConfirmedAndResetFireDistinctEvents) {
    World w;
    const std::uint32_t svc = w.f.invoke("ble_svc_serial_start", {});
    w.f.invoke("ble_svc_serial_set_callbacks", {svc, 256, 0x10000800, 0xbeaf});

    w.bt->notify_tx_confirmed();
    w.bt->notify_rpc_reset();
    w.bt->pump(w.f.memory, 100);

    auto sent = w.f.work_queue.pop();
    ASSERT_TRUE(sent.has_value());
    EXPECT_EQ(sent->args[0], 1u); // DataSent
    EXPECT_EQ(sent->args[3], 0xbeafu);

    auto reset = w.f.work_queue.pop();
    ASSERT_TRUE(reset.has_value());
    EXPECT_EQ(reset->args[0], 2u); // BleResetRequest
}

TEST(BtSerialTest, StatusChangedFiresOnCentralConnect) {
    World w;
    w.f.invoke("bt_set_status_changed_callback", {0, 0x10000900, 0xc0de});
    w.bt->notify_central_connected(185);
    w.bt->pump(w.f.memory, 100);

    auto item = w.f.work_queue.pop();
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->function.value, 0x10000900u);
    EXPECT_EQ(item->args[0], 3u); // BtStatusConnected
    EXPECT_EQ(item->args[1], 0xc0deu);
}

TEST(BtSerialTest, EmptyBackendWithoutBridgeIsTruthful) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::BtService bt{f.handles, heap.value(), f.work_queue};
    ASSERT_TRUE(bt.register_handlers(f.dispatcher).has_value());

    // No bridge: lifecycle works, tx reports success into the void like a
    // flipper advertising with no central, and no event ever materializes.
    const std::uint32_t svc = f.invoke("ble_svc_serial_start", {});
    ASSERT_NE(svc, 0u);
    f.invoke("ble_svc_serial_set_callbacks", {svc, 256, 0x10000800, 0});
    std::vector<std::uint8_t> payload = {1, 2, 3};
    f.write_bytes(0x20004000, payload);
    EXPECT_EQ(f.invoke("ble_svc_serial_update_tx", {svc, 0x20004000, 3}), 1u);
    bt.pump(f.memory, 100);
    EXPECT_TRUE(f.work_queue.empty());
}

TEST(BtSerialTest, ProfileWrapperSharesTheSameSerialState) {
    World w;
    // The profile-level api funnels into the same logical service: callbacks
    // armed through the profile receive svc-level events and vice versa.
    const std::uint32_t profile = 0x20006000; // profile structs are raw memory, any value
    w.f.invoke("ble_profile_serial_set_event_callback", {profile, 128, 0x10000800, 0xf00d});
    ASSERT_EQ(w.bridge->credits.size(), 1u);
    EXPECT_EQ(w.bridge->credits[0], 128u);

    w.bt->notify_serial_rx({0xaa});
    w.bt->pump(w.f.memory, 100);
    auto item = w.f.work_queue.pop();
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->args[3], 0xf00du);
}
