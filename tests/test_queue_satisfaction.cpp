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
