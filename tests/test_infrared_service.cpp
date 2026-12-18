#include <gtest/gtest.h>

#include <bit>
#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/memory/handle_table.h>
#include <narval/runtime/guest_invoker.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/hardware/infrared_service.h>

namespace {

// Fake invoker playing the role of the guest encoder callback: each call
// writes the next canned (duration, level) pair into the out-param cells
// and reports the scripted state sequence.
class FakeInvoker : public narval::GuestInvoker {
public:
    struct Step {
        std::uint32_t duration;
        std::uint32_t level;
        std::uint32_t state;
    };

    std::vector<Step> steps;
    std::size_t position = 0;
    narval::GuestMemory* memory = nullptr;
    std::vector<std::array<std::uint32_t, 4>> calls;

    narval::Result<std::uint32_t> invoke_sync(
        std::uint32_t /*function*/,
        std::array<std::uint32_t, 4> args,
        std::uint8_t arg_count) override {
        calls.push_back(args);
        if(position >= steps.size() || memory == nullptr || arg_count < 3) {
            return narval::Result<std::uint32_t>::success(2u); // LastDone
        }
        const Step& step = steps[position++];
        (void)memory->write_u32(narval::GuestPtr{args[1]}, step.duration);
        (void)memory->write_u32(narval::GuestPtr{args[2]}, step.level);
        return narval::Result<std::uint32_t>::success(step.state);
    }
};

struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::HandleTable handles;
    narval::GuestWorkQueue work_queue;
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

    void invoke(const char* name, std::initializer_list<std::uint32_t> args, float s0 = 0.0f) {
        cpu.r = {0};
        cpu.s = {0};
        std::size_t i = 0;
        for(std::uint32_t a : args) cpu.r[i++] = a;
        cpu.s[0] = std::bit_cast<std::uint32_t>(s0);
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        ASSERT_TRUE(handler != nullptr);
        auto result = (*handler)(invocation);
        ASSERT_TRUE(result.has_value());
    }
};

} // namespace

TEST(InfraredServiceTest, PumpAccumulatesCallbackPairsUntilLastDone) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::InfraredService service{f.work_queue, heap.value(), f.handles};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());

    FakeInvoker invoker;
    invoker.memory = &f.memory;
    invoker.steps = {
        {9000, 1, 0}, {4500, 0, 0}, {560, 1, 0}, {560, 0, 2}, // last: LastDone
    };
    service.set_guest_invoker(&invoker);

    f.invoke("furi_hal_infrared_async_tx_set_data_isr_callback", {0x10001000, 0xdead});
    f.invoke("furi_hal_infrared_async_tx_start", {38000}, 0.33f);

    auto transmission = service.poll_transmission();
    ASSERT_TRUE(transmission.has_value());
    EXPECT_EQ(transmission->frequency, 38000u);
    ASSERT_EQ(transmission->durations.size(), 4u);
    EXPECT_EQ(transmission->durations[0], 9000u);
    EXPECT_EQ(transmission->durations[3], 560u);
    EXPECT_TRUE(transmission->start_from_mark);

    // callback received context + writable cells each iteration
    ASSERT_EQ(invoker.calls.size(), 4u);
    EXPECT_EQ(invoker.calls[0][0], 0xdeadu);
    EXPECT_NE(invoker.calls[0][1], 0u);
}

TEST(InfraredServiceTest, PumpStopsWithoutCallback) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::InfraredService service{f.work_queue, heap.value(), f.handles};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());

    f.invoke("furi_hal_infrared_async_tx_start", {38000});
    EXPECT_FALSE(service.poll_transmission().has_value());
}

TEST(InfraredServiceTest, SendRawExtReadsGuestTimingsDirectly) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::InfraredService service{f.work_queue, heap.value(), f.handles};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());

    for(std::uint32_t i = 0; i < 3; ++i) {
        ASSERT_TRUE(f.memory.write_u32(narval::GuestPtr{0x20001000 + i * 4}, 1000 * (i + 1)).has_value());
    }
    // ptr r0, count r1, start_from_mark r2, freq r3, duty s0
    f.invoke("infrared_send_raw_ext", {0x20001000, 3, 1, 40000}, 0.5f);

    auto transmission = service.poll_transmission();
    ASSERT_TRUE(transmission.has_value());
    EXPECT_EQ(transmission->frequency, 40000u);
    ASSERT_EQ(transmission->durations.size(), 3u);
    EXPECT_EQ(transmission->durations[0], 1000u);
    EXPECT_EQ(transmission->durations[2], 3000u);
    EXPECT_TRUE(transmission->start_from_mark);
    EXPECT_FLOAT_EQ(transmission->duty_cycle, 0.5f);
}

TEST(InfraredServiceTest, IsBusyReturnsFalseAfterSynchronousCompletion) {
    Fixture f;
    auto heap = narval::GuestHeap::create(f.memory, narval::GuestPtr{0x20000000}, 64 * 1024);
    ASSERT_TRUE(heap.has_value());
    narval::InfraredService service{f.work_queue, heap.value(), f.handles};
    ASSERT_TRUE(service.register_handlers(f.dispatcher).has_value());

    narval::ApiInvocation invocation(f.placement, f.cpu, f.memory);
    const narval::ApiHandler* handler = f.dispatcher.handler_for("furi_hal_infrared_is_busy");
    ASSERT_TRUE(handler != nullptr);
    ASSERT_TRUE((*handler)(invocation).has_value());
    EXPECT_EQ(f.cpu.r[0], 0u);
}
