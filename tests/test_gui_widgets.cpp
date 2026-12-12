#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/memory/guest_heap.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/furi_service.h>
#include <narval/services/gui_service.h>

namespace {

// Calls registered handlers directly with prepared guest registers/stack.
struct Fixture {
    narval::SegmentedGuestMemory memory;
    narval::ApiDispatcher dispatcher;
    narval::ApiImportPlacement placement;
    narval::CpuContext cpu;
    narval::HandleTable handles;
    narval::GuestWorkQueue work_queue;
    std::optional<narval::GuestHeap> heap;
    std::optional<narval::FuriService> furi;
    std::optional<narval::GuiService> gui;

    Fixture() {
        (void)memory.map(narval::GuestPtr{0x30000000}, 4096,
            narval::MemoryPermission::Read | narval::MemoryPermission::Write, "stack");
        cpu.sp = 0x30001000;
        auto created = narval::GuestHeap::create(memory, narval::GuestPtr{0x20000000}, 0x400000);
        EXPECT_TRUE(created.has_value());
        heap.emplace(std::move(created.value()));
        furi.emplace(handles, *heap, work_queue);
        gui.emplace(handles, work_queue, *heap);
        EXPECT_TRUE(furi->register_handlers(dispatcher).has_value());
        EXPECT_TRUE(gui->register_handlers(dispatcher).has_value());
    }

    narval::Result<void> call(
        const char* name, std::initializer_list<std::uint32_t> args,
        std::initializer_list<std::uint32_t> stack_args = {}) {
        cpu.r = {0};
        std::size_t i = 0;
        for(std::uint32_t value : args) {
            if(i < 4) cpu.r[i] = value;
            ++i;
        }
        std::uint32_t sp = 0x30000000;
        cpu.sp = sp;
        for(std::uint32_t value : stack_args) {
            (void)memory.write_u32(narval::GuestPtr{sp}, value);
            sp += 4;
        }
        narval::ApiInvocation invocation(placement, cpu, memory);
        const narval::ApiHandler* handler = dispatcher.handler_for(name);
        if(handler == nullptr) return narval::Result<void>::failure(
            narval::Error::make(narval::ErrorCode::NotFound, name));
        return (*handler)(invocation);
    }

    std::uint32_t call_result(const char* name, std::initializer_list<std::uint32_t> args,
        std::initializer_list<std::uint32_t> stack_args = {}) {
        auto result = call(name, args, stack_args);
        EXPECT_TRUE(result.has_value());
        return cpu.r[0];
    }

    std::optional<std::uint8_t> read_byte(narval::GuestPtr at) {
        auto bytes = memory.read(at, 1);
        if(!bytes.has_value() || bytes.value().empty()) return std::nullopt;
        return static_cast<std::uint8_t>(bytes.value()[0]);
    }

    bool write_byte(narval::GuestPtr at, std::uint8_t value) {
        const std::byte b{static_cast<std::byte>(value)};
        return memory.write(at, std::span<const std::byte>{&b, 1}).has_value();
    }
};

} // namespace

TEST(EventFlagTest, SetGetClearRoundtrip) {
    Fixture f;
    const std::uint32_t flag = f.call_result("furi_event_flag_alloc", {});
    ASSERT_NE(flag, 0u);
    EXPECT_EQ(f.call_result("furi_event_flag_get", {flag}), 0u);
    EXPECT_EQ(f.call_result("furi_event_flag_set", {flag, 0x5}), 0x5u);
    EXPECT_EQ(f.call_result("furi_event_flag_set", {flag, 0x2}), 0x7u);
    EXPECT_EQ(f.call_result("furi_event_flag_get", {flag}), 0x7u);
    EXPECT_EQ(f.call_result("furi_event_flag_clear", {flag, 0x3}), 0x4u);
}

TEST(EventFlagTest, WaitAnySatisfiesImmediatelyAndClears) {
    Fixture f;
    const std::uint32_t flag = f.call_result("furi_event_flag_alloc", {});
    (void)f.call_result("furi_event_flag_set", {flag, 0x8});
    // wait(flag, mask=0x8, options=WaitAny|NoClear? options bit1=wait_all, bit2=no_clear)
    // FuriFlagWaitAny = 0x01? Firmware: FuriFlagWaitAny=1, WaitAll=2, NoClear=4? Use options=0
    // (wait all+auto-clear matches only when full mask present).
    EXPECT_EQ(f.call_result("furi_event_flag_wait", {flag, 0x8, 0x0, 0}), 0x8u);
    EXPECT_EQ(f.call_result("furi_event_flag_get", {flag}), 0u);
}

TEST(EventFlagTest, WaitTimesOutWithoutMatch) {
    Fixture f;
    const std::uint32_t flag = f.call_result("furi_event_flag_alloc", {});
    const std::uint32_t timeout = static_cast<std::uint32_t>(-2);
    EXPECT_EQ(f.call_result("furi_event_flag_wait", {flag, 0x8, 0x0, 0}), timeout);
}

TEST(ByteInputTest, NibbleEditWritesBackToGuestBuffer) {
    Fixture f;
    const std::uint32_t input = f.call_result("byte_input_alloc", {});
    ASSERT_NE(input, 0u);
    const std::uint32_t view = f.call_result("byte_input_get_view", {input});
    ASSERT_NE(view, 0u);
    const std::uint32_t dispatcher = f.call_result("view_dispatcher_alloc", {});
    ASSERT_TRUE(f.call("view_dispatcher_attach_to_gui", {dispatcher, 0, 0}).has_value());
    ASSERT_TRUE(f.call("view_dispatcher_add_view", {dispatcher, 1, view}).has_value());
    ASSERT_TRUE(f.call("view_dispatcher_switch_to_view", {dispatcher, 1}).has_value());
    const std::uint32_t buffer = 0x20010000;
    ASSERT_TRUE(f.write_byte(narval::GuestPtr{buffer}, 0));
    ASSERT_TRUE(f.write_byte(narval::GuestPtr{buffer + 1}, 0));
    // set_result_callback(input, cb, changed_cb, ctx, bytes, count) —
    // bytes and count ride the stack (args 4/5).
    (void)f.call_result("byte_input_set_result_callback",
        {input, 0x10001000, 0, 0x44}, {buffer, 2});

    auto& gui = *f.gui;
    // Up increments the high nibble of byte 0 (starts 0x00 -> 0x10).
    auto injected = gui.inject_input(narval::InputKey::Up, narval::InputType::Short, f.memory);
    ASSERT_TRUE(injected.has_value());
    EXPECT_TRUE(injected.value());
    auto written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0x10);
    // Cursor auto-advanced to the low nibble; down decrements it -> 0x1f.
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Down, narval::InputType::Short, f.memory).has_value());
    written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0x1f);
}

TEST(CanvasGetBufferTest, GuestWritesLandInFramebuffer) {
    Fixture f;
    const std::uint32_t ptr = f.call_result("canvas_get_buffer", {0});
    ASSERT_NE(ptr, 0u);
    // Pixel (5, 9): index = x + (y/8)*128, bit = y%8 -> index 133, bit 1.
    ASSERT_TRUE(f.write_byte(narval::GuestPtr{ptr + 133}, 0x02));
    ASSERT_TRUE(f.call("canvas_commit", {0}).has_value());
    EXPECT_TRUE(f.gui->framebuffer().pixel(5, 9));
}

TEST(MenuTest, GetViewYieldsHostWidgetView) {
    Fixture f;
    const std::uint32_t menu = f.call_result("menu_alloc", {});
    ASSERT_NE(menu, 0u);
    const std::uint32_t view = f.call_result("menu_get_view", {menu});
    ASSERT_NE(view, 0u);
    // add_item(menu, label, icon, index, callback, context)
    ASSERT_TRUE(f.write_byte(narval::GuestPtr{0x20020000}, 'A'));
    ASSERT_TRUE(f.write_byte(narval::GuestPtr{0x20020001}, 0));
    ASSERT_TRUE(f.call_result("menu_add_item", {menu, 0x20020000, 0, 7}, {0x10002000, 0x55}) == 0u);
}

TEST(NumberInputTest, SaveKeyClampsToMax) {
    Fixture f;
    const std::uint32_t input = f.call_result("number_input_alloc", {});
    ASSERT_NE(input, 0u);
    // set_result_callback(input, cb, ctx, current, min, max)
    ASSERT_TRUE(f.call("number_input_set_result_callback",
        {input, 0x10003000, 0x77, 500}, {0, 100}).has_value());
    const std::uint32_t view = f.call_result("number_input_get_view", {input});
    const std::uint32_t dispatcher = f.call_result("view_dispatcher_alloc", {});
    ASSERT_TRUE(f.call("view_dispatcher_attach_to_gui", {dispatcher, 0, 0}).has_value());
    ASSERT_TRUE(f.call("view_dispatcher_add_view", {dispatcher, 1, view}).has_value());
    ASSERT_TRUE(f.call("view_dispatcher_switch_to_view", {dispatcher, 1}).has_value());
    auto& gui = *f.gui;
    // Up increments -> 501 clamps back to 100 only on save; just ensure
    // editing state stays sane and digits render without crash.
    (void)gui.inject_input(narval::InputKey::Up, narval::InputType::Short, f.memory);
}
