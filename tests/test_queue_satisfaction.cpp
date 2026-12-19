#include <gtest/gtest.h>

#include <optional>
#include <vector>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/guest_heap.h>
#include <narval/memory/handle_table.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>

namespace {

using narval::CpuContext;
using narval::FuriService;
using narval::GuestPtr;
using narval::MemoryPermission;
using narval::WaitDescriptor;
using narval::WaitReason;

// Firmware status codes (furi/core/common_defines.h): ok=0, timeout=-2.
constexpr std::uint32_t kStatusOk = 0;
constexpr std::uint32_t kStatusTimeout = static_cast<std::uint32_t>(-2);

// The queue wait-satisfaction path is the deepest continuation logic in the
// runtime: a blocked guest resumes with its operation completed out from
// under it. These tests pin the contract without spinning up a CPU engine.
struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::HandleTable handles;
    narval::ApiDispatcher dispatcher;
    narval::GuestWorkQueue work_queue;
    std::optional<narval::GuestHeap> heap;
    std::optional<FuriService> furi;

    Fixture() {
        (void)memory.map(
            GuestPtr{0x30000000}, 0x10000,
            MemoryPermission::Read | MemoryPermission::Write,
            "stack");
        auto created = narval::GuestHeap::create(memory, GuestPtr{0x20000000}, 0x1000000);
        if(created) heap.emplace(std::move(created.value()));
        furi.emplace(handles, *heap, work_queue);
        (void)furi->register_handlers(dispatcher);
    }

    // Calls an api by name with up to 3 args, r0-filled; returns r0 result.
    std::uint32_t call(const char* name, std::vector<std::uint32_t> args, CpuContext& cpu) {
        cpu.r = {0};
        for(std::size_t i = 0; i < args.size() && i < 4; ++i) cpu.r[i] = args[i];
        const narval::ApiImportPlacement placement;
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        EXPECT_NE(handler, nullptr);
        if(handler == nullptr) return 0;
        auto result = (*handler)(invocation);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }

    void write_bytes(std::uint32_t address, const std::vector<std::uint8_t>& data) {
        std::vector<std::byte> bytes;
        for(auto b : data) bytes.push_back(static_cast<std::byte>(b));
        (void)memory.write(GuestPtr{address}, bytes);
    }
    std::vector<std::uint8_t> read_bytes(std::uint32_t address, std::size_t n) {
        auto bytes = memory.read(GuestPtr{address}, n);
        std::vector<std::uint8_t> out;
        if(!bytes) return out;
        for(auto b : bytes.value()) out.push_back(static_cast<std::uint8_t>(b));
        return out;
    }
};

TEST(QueueSatisfaction, EmptyWaitSatisfiesWhenMessageAvailable) {
    Fixture f;
    CpuContext cpu;
    const std::uint32_t queue = f.call("furi_message_queue_alloc", {4, 8, 0}, cpu);
    ASSERT_NE(queue, 0u);

    // Guest writes an 8-byte message and puts it — the queue now holds it.
    f.write_bytes(0x30000100, {1, 2, 3, 4, 5, 6, 7, 8});
    ASSERT_EQ(f.call("furi_message_queue_put", {queue, 0x30000100, 0}, cpu), kStatusOk);

    // A consumer blocked in queue_get with out_ptr in r1 must receive the
    // message bytes at that pointer and complete with status_ok.
    CpuContext captured;
    captured.r = {0};
    captured.r[1] = 0x30000200;
    WaitDescriptor wait;
    wait.reason = WaitReason::MessageQueueEmpty;
    wait.object_handle = queue;
    auto satisfied = f.furi->try_satisfy_wait(wait, captured, f.memory);
    ASSERT_TRUE(satisfied.has_value());
    EXPECT_EQ(*satisfied, kStatusOk);
    EXPECT_EQ(f.read_bytes(0x30000200, 8), (std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8}));

    // The queue is empty now: a fresh wait must NOT satisfy.
    EXPECT_FALSE(f.furi->try_satisfy_wait(wait, captured, f.memory).has_value());
}

TEST(QueueSatisfaction, EmptyWaitTimesOutWhenDeadlinePasses) {
    Fixture f;
    CpuContext cpu;
    const std::uint32_t queue = f.call("furi_message_queue_alloc", {4, 8, 0}, cpu);
    ASSERT_NE(queue, 0u);

    CpuContext captured;
    captured.r = {0};
    WaitDescriptor wait;
    wait.reason = WaitReason::MessageQueueEmpty;
    wait.object_handle = queue;
    wait.wake_tick = 100; // deadline far behind the current tick once advanced

    // Not yet expired: stays blocked.
    EXPECT_FALSE(f.furi->try_satisfy_wait(wait, captured, f.memory).has_value());

    f.furi->advance_ticks(200);
    auto satisfied = f.furi->try_satisfy_wait(wait, captured, f.memory);
    ASSERT_TRUE(satisfied.has_value());
    EXPECT_EQ(*satisfied, kStatusTimeout);
}

TEST(QueueSatisfaction, WaitOnFreedQueueReportsTimeoutNotCrash) {
    Fixture f;
    CpuContext cpu;
    const std::uint32_t queue = f.call("furi_message_queue_alloc", {4, 8, 0}, cpu);
    ASSERT_NE(queue, 0u);
    f.call("furi_message_queue_free", {queue}, cpu);

    CpuContext captured;
    captured.r = {0};
    WaitDescriptor wait;
    wait.reason = WaitReason::MessageQueueEmpty;
    wait.object_handle = queue;
    auto satisfied = f.furi->try_satisfy_wait(wait, captured, f.memory);
    ASSERT_TRUE(satisfied.has_value());
    EXPECT_EQ(*satisfied, kStatusTimeout);
}

TEST(QueueSatisfaction, FullWaitDeliversBlockedMessageWhenSpaceFrees) {
    Fixture f;
    CpuContext cpu;
    // Capacity 1, 4-byte messages.
    const std::uint32_t queue = f.call("furi_message_queue_alloc", {1, 4, 0}, cpu);
    ASSERT_NE(queue, 0u);

    f.write_bytes(0x30000100, {0xaa, 0xbb, 0xcc, 0xdd});
    ASSERT_EQ(f.call("furi_message_queue_put", {queue, 0x30000100, 0}, cpu), kStatusOk);
    // Queue is now full; a consumer drains it.
    CpuContext drain;
    drain.r = {0};
    drain.r[1] = 0x30000300;
    ASSERT_EQ(f.call("furi_message_queue_get", {queue, 0x30000300, 0}, cpu), kStatusOk);

    // The producer that blocked in queue_put has its message pointer in r1;
    // satisfaction must copy those bytes into the queue and report ok.
    f.write_bytes(0x30000200, {9, 8, 7, 6});
    CpuContext captured;
    captured.r = {0};
    captured.r[1] = 0x30000200;
    WaitDescriptor wait;
    wait.reason = WaitReason::MessageQueueFull;
    wait.object_handle = queue;
    auto satisfied = f.furi->try_satisfy_wait(wait, captured, f.memory);
    ASSERT_TRUE(satisfied.has_value());
    EXPECT_EQ(*satisfied, kStatusOk);

    // And the enqueued bytes must be exactly what the blocked producer wrote.
    CpuContext redrain;
    redrain.r = {0};
    redrain.r[1] = 0x30000400;
    ASSERT_EQ(f.call("furi_message_queue_get", {queue, 0x30000400, 0}, cpu), kStatusOk);
    EXPECT_EQ(f.read_bytes(0x30000400, 4), (std::vector<std::uint8_t>{9, 8, 7, 6}));
}

TEST(QueueSatisfaction, FullWaitStaysBlockedWhileQueueFull) {
    Fixture f;
    CpuContext cpu;
    const std::uint32_t queue = f.call("furi_message_queue_alloc", {1, 4, 0}, cpu);
    ASSERT_NE(queue, 0u);
    f.write_bytes(0x30000100, {1, 1, 1, 1});
    ASSERT_EQ(f.call("furi_message_queue_put", {queue, 0x30000100, 0}, cpu), kStatusOk);

    CpuContext captured;
    captured.r = {0};
    captured.r[1] = 0x30000200;
    WaitDescriptor wait;
    wait.reason = WaitReason::MessageQueueFull;
    wait.object_handle = queue;
    EXPECT_FALSE(f.furi->try_satisfy_wait(wait, captured, f.memory).has_value());
}

} // namespace

// ---------------------------------------------------------------------------
// Service-api queue consumption: firmware-internal apps compile the private
// client side of bt_api.c into themselves — they post BtMessages into the bt
// record's queue and block on the api lock. The host consumes synchronously
// at put time; these tests pin the message ABI and the lock contract.
// ---------------------------------------------------------------------------

TEST(FuriServiceApiQueues, BtGetSettingsIsAnsweredAndLockRaised) {
    Fixture fixture;
    CpuContext cpu;
    cpu.sp = 0x3000f000;

    // Open the bt record — materializes the struct with queue at +0x18.
    fixture.write_bytes(0x30000100, {'b', 't', 0});
    const std::uint32_t record = fixture.call("furi_record_open", {0x30000100}, cpu);
    ASSERT_NE(record, 0u);
    auto queue_bytes = fixture.read_bytes(record + 0x18, 4);
    ASSERT_EQ(queue_bytes.size(), 4u);
    const std::uint32_t queue = queue_bytes[0] | (queue_bytes[1] << 8u) |
        (queue_bytes[2] << 16u) | (queue_bytes[3] << 24u);
    ASSERT_NE(queue, 0u);

    const std::uint32_t flag = fixture.call("furi_event_flag_alloc", {}, cpu);
    ASSERT_NE(flag, 0u);

    // BtMessage { lock @0, type @4 (1 byte), data ptr @8 } — GetSettings = 8.
    const std::uint32_t msg = 0x30000200;
    const std::uint32_t settings_out = 0x30000300;
    fixture.write_bytes(msg, {
        static_cast<std::uint8_t>(flag & 0xff), static_cast<std::uint8_t>((flag >> 8u) & 0xff),
        static_cast<std::uint8_t>((flag >> 16u) & 0xff), static_cast<std::uint8_t>((flag >> 24u) & 0xff),
        8, 0, 0, 0,
        static_cast<std::uint8_t>(settings_out & 0xff), static_cast<std::uint8_t>((settings_out >> 8u) & 0xff),
        static_cast<std::uint8_t>((settings_out >> 16u) & 0xff), static_cast<std::uint8_t>((settings_out >> 24u) & 0xff),
    });
    fixture.write_bytes(settings_out, {0});

    const std::uint32_t put = fixture.call("furi_message_queue_put", {queue, msg, 0}, cpu);
    EXPECT_EQ(put, 0u); // FuriStatusOk

    // Settings answered: enabled byte nonzero (host bt subsystem operational).
    auto settings = fixture.read_bytes(settings_out, 1);
    ASSERT_EQ(settings.size(), 1u);
    EXPECT_NE(settings[0], 0u);

    // Lock raised: a zero-timeout wait observes bits instead of timing out.
    const std::uint32_t wait = fixture.call("furi_event_flag_wait", {flag, 1, 0}, cpu);
    EXPECT_NE(wait, 0x80000000u + 3u); // not a timeout status
}

TEST(FuriServiceApiQueues, BtSetSettingsTogglesState) {
    Fixture fixture;
    CpuContext cpu;
    cpu.sp = 0x3000f000;
    fixture.write_bytes(0x30000100, {'b', 't', 0});
    const std::uint32_t record = fixture.call("furi_record_open", {0x30000100}, cpu);
    auto queue_bytes = fixture.read_bytes(record + 0x18, 4);
    const std::uint32_t queue = queue_bytes[0] | (queue_bytes[1] << 8u) |
        (queue_bytes[2] << 16u) | (queue_bytes[3] << 24u);
    const std::uint32_t flag = fixture.call("furi_event_flag_alloc", {}, cpu);

    const std::uint32_t msg = 0x30000200;
    const std::uint32_t settings_in = 0x30000300;
    const std::uint32_t settings_out = 0x30000400;
    // SetSettings = 9 with enabled=false.
    fixture.write_bytes(settings_in, {0});
    fixture.write_bytes(msg, {
        static_cast<std::uint8_t>(flag & 0xff), static_cast<std::uint8_t>((flag >> 8u) & 0xff),
        static_cast<std::uint8_t>((flag >> 16u) & 0xff), static_cast<std::uint8_t>((flag >> 24u) & 0xff),
        9, 0, 0, 0,
        static_cast<std::uint8_t>(settings_in & 0xff), static_cast<std::uint8_t>((settings_in >> 8u) & 0xff),
        static_cast<std::uint8_t>((settings_in >> 16u) & 0xff), static_cast<std::uint8_t>((settings_in >> 24u) & 0xff),
    });
    fixture.call("furi_message_queue_put", {queue, msg, 0}, cpu);

    // Follow-up GetSettings must reflect the toggled state.
    fixture.write_bytes(settings_out, {0xff});
    fixture.write_bytes(msg + 4, {8, 0, 0, 0});
    fixture.write_bytes(msg + 8, {
        static_cast<std::uint8_t>(settings_out & 0xff), static_cast<std::uint8_t>((settings_out >> 8u) & 0xff),
        static_cast<std::uint8_t>((settings_out >> 16u) & 0xff), static_cast<std::uint8_t>((settings_out >> 24u) & 0xff),
    });
    fixture.call("furi_message_queue_put", {queue, msg, 0}, cpu);
    auto settings = fixture.read_bytes(settings_out, 1);
    ASSERT_EQ(settings.size(), 1u);
    EXPECT_EQ(settings[0], 0u);
}

TEST(FuriServiceApiQueues, OtgStateTracksEnableDisable) {
    Fixture fixture;
    CpuContext cpu;
    cpu.sp = 0x3000f000;
    EXPECT_EQ(fixture.call("furi_hal_power_is_otg_enabled", {}, cpu), 0u);
    EXPECT_EQ(fixture.call("furi_hal_power_enable_otg", {}, cpu), 1u);
    EXPECT_EQ(fixture.call("furi_hal_power_is_otg_enabled", {}, cpu), 1u);
    fixture.call("furi_hal_power_disable_otg", {}, cpu);
    EXPECT_EQ(fixture.call("furi_hal_power_is_otg_enabled", {}, cpu), 0u);
}
