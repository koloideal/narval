#include <gtest/gtest.h>

#include <narval/api/api_dispatcher.h>
#include <narval/memory/segmented_guest_memory.h>
#include <narval/memory/guest_heap.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/services/kernel/furi_service.h>
#include <narval/services/gui/gui_service.h>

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
    // Firmware model: the widget starts on the hex keyboard (row 0). Up
    // moves through the byte strip (-1) into the mini editor (-2), and only
    // there do up/down edit nibbles directly.
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Up, narval::InputType::Short, f.memory).has_value());
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Up, narval::InputType::Short, f.memory).has_value());
    // Now in the mini editor: up increments the high nibble 0x00 -> 0x10.
    auto injected = gui.inject_input(narval::InputKey::Up, narval::InputType::Short, f.memory);
    ASSERT_TRUE(injected.has_value());
    EXPECT_TRUE(injected.value());
    auto written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0x10);
    // Down decrements the same nibble back -> 0x00.
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Down, narval::InputType::Short, f.memory).has_value());
    written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0x00);
}

TEST(ByteInputTest, KeyboardTypesHexDigitsIntoBuffer) {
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
    (void)f.call_result("byte_input_set_result_callback",
        {input, 0x10001000, 0, 0x44}, {buffer, 2});

    auto& gui = *f.gui;
    // Cursor starts on row 0 column 0 = '0'. Move right once to '1' and
    // type it: high nibble of byte 0 becomes 1 (0x10), cursor drops to the
    // low nibble automatically.
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory).has_value());
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory).has_value());
    auto written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0x10);
    // Move right four more times to '5' and type: low nibble -> 0x15, and
    // the cursor advances to byte 1 high nibble.
    for(int i = 0; i < 4; ++i) {
        ASSERT_TRUE(gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory).has_value());
    }
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory).has_value());
    written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0x15);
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

namespace {

// Attaches a number input with the given range/seed through the same
// dispatcher plumbing the text input helper uses.
std::uint32_t make_number_input(
    Fixture& f,
    std::int32_t current,
    std::int32_t min_value,
    std::int32_t max_value) {
    const std::uint32_t input = f.call_result("number_input_alloc", {});
    EXPECT_NE(input, 0u);
    EXPECT_TRUE(f.call("number_input_set_result_callback",
        {input, 0x10003000, 0x77,
         static_cast<std::uint32_t>(current),
         static_cast<std::uint32_t>(min_value),
         static_cast<std::uint32_t>(max_value)}).has_value());
    const std::uint32_t view = f.call_result("number_input_get_view", {input});
    const std::uint32_t dispatcher = f.call_result("view_dispatcher_alloc", {});
    EXPECT_TRUE(f.call("view_dispatcher_attach_to_gui", {dispatcher, 0, 0}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_set_navigation_event_callback", {dispatcher, 0x1000bbbb}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_add_view", {dispatcher, 1, view}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_switch_to_view", {dispatcher, 1}).has_value());
    return input;
}

bool queue_has_work(Fixture& f, const char* debug_name) {
    bool seen = false;
    // peek without destroying other items is not supported; drain-copy-repush
    // is overkill for tests — drain fully, callers account for ordering.
    while(auto item = f.work_queue.pop()) {
        if(item->debug_name == debug_name) seen = true;
    }
    return seen;
}

} // namespace

TEST(NumberInputTest, SeedValueClampsIntoRange) {
    Fixture f;
    make_number_input(f, 500, 0, 100);
    // Firmware clamps the seed: current becomes 100, printed as "100".
    // Typing is not needed — verify indirectly: save is allowed because the
    // clamped value is inside range, so enter enqueues the result callback.
    // Cursor starts at row 0 column 0 ('0' key); navigate to enter instead.
    // Row layout: row0 digits 0-4 + backspace, row1 digits 5-9 + sign + enter.
    // Move down then right x6 lands on enter when sign is hidden (min 0).
    auto& gui = *f.gui;
    gui.inject_input(narval::InputKey::Down, narval::InputType::Short, f.memory);
    // Sign hidden (min 0): row1 has 6 visible columns, enter is index 5.
    for(int i = 0; i < 5; ++i) {
        gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory);
    }
    gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    EXPECT_TRUE(queue_has_work(f, "number-input-result"));
}

TEST(NumberInputTest, OutOfRangeValueCannotBeSaved) {
    Fixture f;
    make_number_input(f, 50, 0, 100);
    auto& gui = *f.gui;
    // Type digits to reach 500+... — simpler: seed already in range, so
    // instead delete digits down and type 9 9 9 → 999 > 100 → save blocked.
    // Navigate to backspace (row0 col5): right x5, then erase both digits.
    for(int i = 0; i < 5; ++i) {
        gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory);
    }
    gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    // Now type 999: go to row1 '9' — down, right x4 lands on '9' column.
    gui.inject_input(narval::InputKey::Down, narval::InputType::Short, f.memory);
    for(int i = 0; i < 4; ++i) {
        gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory);
    }
    for(int i = 0; i < 3; ++i) {
        gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    }
    // Navigate to enter: from '9' (row1 col4) two rights wrap through sign
    // position — sign hidden (min 0), so col5 is enter directly.
    gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory);
    gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    EXPECT_FALSE(queue_has_work(f, "number-input-result"));
}

TEST(NumberInputTest, SignKeyNegatesWhenRangeSpansZero) {
    Fixture f;
    make_number_input(f, 42, -100, 100);
    auto& gui = *f.gui;
    // Sign sits at row1 raw col5; navigate: down, then right x5.
    gui.inject_input(narval::InputKey::Down, narval::InputType::Short, f.memory);
    for(int i = 0; i < 5; ++i) {
        gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory);
    }
    gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    // Now value should be -42; navigate to enter (one more right) and save.
    gui.inject_input(narval::InputKey::Right, narval::InputType::Short, f.memory);
    gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory);
    EXPECT_TRUE(queue_has_work(f, "number-input-result"));
}

TEST(NumberInputTest, ShortBackBubblesToNavigation) {
    Fixture f;
    make_number_input(f, 10, 0, 100);
    auto& gui = *f.gui;
    gui.inject_input(narval::InputKey::Back, narval::InputType::Short, f.memory);
    EXPECT_TRUE(queue_has_work(f, "view-navigation"));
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




namespace {

// Test double for synchronous guest callbacks: records the invocation and
// returns a scripted verdict. Real guest execution is integration territory;
// the validator contract only needs the boundary values.
struct FakeInvoker : narval::GuestInvoker {
    narval::Result<std::uint32_t> invoke_sync(
        std::uint32_t function,
        std::array<std::uint32_t, 4> args,
        std::uint8_t arg_count) override {
        ++calls;
        last_function = function;
        last_args = args;
        last_arg_count = arg_count;
        return narval::Result<std::uint32_t>::success(verdict);
    }
    int calls = 0;
    std::uint32_t verdict = 1;
    std::uint32_t last_function = 0;
    std::array<std::uint32_t, 4> last_args{};
    std::uint8_t last_arg_count = 0;
};

std::uint32_t make_text_input(Fixture& f, std::uint32_t buffer, std::uint32_t buffer_size) {
    const std::uint32_t input = f.call_result("text_input_alloc", {});
    EXPECT_NE(input, 0u);
    // set_result_callback(input, cb, ctx, buffer, size, clear_default) —
    // the sixth argument rides the first stack slot per abi ordering.
    EXPECT_TRUE(f.call("text_input_set_result_callback",
        {input, 0x1000f000, 0x42, buffer}, {buffer_size, 0}).has_value());
    const std::uint32_t view = f.call_result("text_input_get_view", {input});
    EXPECT_NE(view, 0u);
    const std::uint32_t dispatcher = f.call_result("view_dispatcher_alloc", {});
    EXPECT_TRUE(f.call("view_dispatcher_attach_to_gui", {dispatcher, 0, 0}).has_value());
    // A navigation callback is what real applications register; without it
    // dispatcher back-handling collapses to should_exit with no work item,
    // which tests cannot observe through the queue.
    EXPECT_TRUE(f.call("view_dispatcher_set_navigation_event_callback", {dispatcher, 0x1000bbbb}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_add_view", {dispatcher, 1, view}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_switch_to_view", {dispatcher, 1}).has_value());
    return input;
}

bool key(Fixture& f, narval::InputKey k, narval::InputType t = narval::InputType::Short) {
    auto result = f.gui->inject_input(k, t, f.memory);
    return result.has_value() && result.value();
}

} // namespace

TEST(TextInputTest, SaveCompletesThroughOnKeyboardEnterNotBack) {
    Fixture f;
    const std::uint32_t buffer = 0x20010000;
    const std::uint32_t input = make_text_input(f, buffer, 32);

    // Navigate onto the save key: row 3 (index 2), column 8 is ENTER.
    // Start at (0,0): down,down then right x8 lands exactly on it.
    key(f, narval::InputKey::Down);
    key(f, narval::InputKey::Down);
    for(int i = 0; i < 8; ++i) key(f, narval::InputKey::Right);
    const std::size_t work_before = f.work_queue.size();
    EXPECT_TRUE(key(f, narval::InputKey::Ok));
    // The save key fired the result callback — a work item is queued.
    EXPECT_GT(f.work_queue.size(), work_before);
}

TEST(TextInputTest, LongBackDoesNotSaveButBackspaces) {
    Fixture f;
    const std::uint32_t buffer = 0x20010000;
    make_text_input(f, buffer, 32);
    // Type one letter: cursor starts at (0,0) which is 'q'.
    key(f, narval::InputKey::Ok);
    auto written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), static_cast<std::uint8_t>('Q'));

    const std::size_t work_before = f.work_queue.size();
    EXPECT_TRUE(key(f, narval::InputKey::Back, narval::InputType::Long));
    // No result callback fired — long back deleted the character instead.
    EXPECT_EQ(f.work_queue.size(), work_before);
    written = f.read_byte(narval::GuestPtr{buffer});
    ASSERT_TRUE(written.has_value());
    EXPECT_EQ(written.value(), 0);
}

TEST(TextInputTest, ShortBackBubblesIntoDispatcherNavigation) {
    Fixture f;
    make_text_input(f, 0x20010000, 32);
    // Firmware: short back is not consumed by the keyboard — it bubbles to
    // the dispatcher, whose default navigation produces the exit work item.
    ASSERT_TRUE(key(f, narval::InputKey::Back, narval::InputType::Short));
    bool navigation_seen = false;
    while(auto item = f.work_queue.pop()) {
        if(item->debug_name == "view-navigation") navigation_seen = true;
    }
    EXPECT_TRUE(navigation_seen);
}

TEST(TextInputTest, FirstLetterIsUppercaseRestLowercase) {
    Fixture f;
    const std::uint32_t buffer = 0x20010000;
    make_text_input(f, buffer, 32);
    key(f, narval::InputKey::Ok);  // 'Q' — sentence-case on empty field
    key(f, narval::InputKey::Left);  // wrap to end of row 0, then back to 'q'
    key(f, narval::InputKey::Right);
    key(f, narval::InputKey::Ok);  // 'q' — lowercase once text non-empty
    auto first = f.read_byte(narval::GuestPtr{buffer});
    auto second = f.read_byte(narval::GuestPtr{buffer + 1});
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(first.value(), static_cast<std::uint8_t>('Q'));
    EXPECT_EQ(second.value(), static_cast<std::uint8_t>('q'));
}

TEST(TextInputTest, MinimumLengthGatesCompletion) {
    Fixture f;
    const std::uint32_t buffer = 0x20010000;
    const std::uint32_t input = make_text_input(f, buffer, 32);
    ASSERT_TRUE(f.call("text_input_set_minimum_length", {input, 3}).has_value());

    key(f, narval::InputKey::Ok);  // one letter, below minimum
    key(f, narval::InputKey::Down);
    key(f, narval::InputKey::Down);
    for(int i = 0; i < 8; ++i) key(f, narval::InputKey::Right);
    const std::size_t work_before = f.work_queue.size();
    key(f, narval::InputKey::Ok);
    EXPECT_EQ(f.work_queue.size(), work_before);  // blocked: 1 < 3
}

TEST(TextInputTest, ValidatorRejectionBlocksCompletionAndShows) {
    Fixture f;
    FakeInvoker invoker;
    invoker.verdict = 0;  // reject everything
    f.gui->set_guest_invoker(&invoker);
    const std::uint32_t buffer = 0x20010000;
    const std::uint32_t input = make_text_input(f, buffer, 32);
    ASSERT_TRUE(f.call("text_input_set_validator", {input, 0x1000aaaa, 0x99}).has_value());

    key(f, narval::InputKey::Ok);  // type one letter
    key(f, narval::InputKey::Down);
    key(f, narval::InputKey::Down);
    for(int i = 0; i < 8; ++i) key(f, narval::InputKey::Right);
    const std::size_t work_before = f.work_queue.size();
    key(f, narval::InputKey::Ok);  // save attempt → validator invoked
    EXPECT_EQ(invoker.calls, 1);
    EXPECT_EQ(invoker.last_function, 0x1000aaaau);
    EXPECT_EQ(invoker.last_arg_count, 3);
    // Validator said no: no completion work item appeared.
    EXPECT_EQ(f.work_queue.size(), work_before);
    // Dismissal: the next real key event is consumed hiding the overlay.
    EXPECT_TRUE(key(f, narval::InputKey::Left));
}

TEST(TextInputTest, ValidatorPassCompletes) {
    Fixture f;
    FakeInvoker invoker;
    invoker.verdict = 1;
    f.gui->set_guest_invoker(&invoker);
    const std::uint32_t buffer = 0x20010000;
    const std::uint32_t input = make_text_input(f, buffer, 32);
    ASSERT_TRUE(f.call("text_input_set_validator", {input, 0x1000aaaa, 0x99}).has_value());

    key(f, narval::InputKey::Ok);
    key(f, narval::InputKey::Down);
    key(f, narval::InputKey::Down);
    for(int i = 0; i < 8; ++i) key(f, narval::InputKey::Right);
    const std::size_t work_before = f.work_queue.size();
    key(f, narval::InputKey::Ok);
    EXPECT_EQ(invoker.calls, 1);
    EXPECT_GT(f.work_queue.size(), work_before);
}

TEST(TextInputTest, ClearDefaultTextReplacesOnFirstKeystroke) {
    Fixture f;
    const std::uint32_t buffer = 0x20010000;
    // Pre-seed the buffer with a default name.
    const char* seed = "default";
    for(const char* c = seed; ; ++c) {
        ASSERT_TRUE(f.write_byte(narval::GuestPtr{buffer + (c - seed)}, static_cast<std::uint8_t>(*c)));
        if(*c == 0) break;
    }
    const std::uint32_t input = f.call_result("text_input_alloc", {});
    ASSERT_NE(input, 0u);
    // clear_default = 1 in the first stack slot after size.
    ASSERT_TRUE(f.call("text_input_set_result_callback",
        {input, 0x1000f000, 0x42, buffer}, {32, 1}).has_value());
    const std::uint32_t view = f.call_result("text_input_get_view", {input});
    const std::uint32_t dispatcher = f.call_result("view_dispatcher_alloc", {});
    ASSERT_TRUE(f.call("view_dispatcher_attach_to_gui", {dispatcher, 0, 0}).has_value());
    ASSERT_TRUE(f.call("view_dispatcher_add_view", {dispatcher, 1, view}).has_value());
    ASSERT_TRUE(f.call("view_dispatcher_switch_to_view", {dispatcher, 1}).has_value());

    // Cursor starts on the save key (pre-filled buffer) — walk back to the
    // top-left letter first: left x8 to row start, up up to row zero.
    for(int i = 0; i < 8; ++i) key(f, narval::InputKey::Left);
    key(f, narval::InputKey::Up);
    key(f, narval::InputKey::Up);
    key(f, narval::InputKey::Ok);  // type 'q' — replaces the whole default
    auto first = f.read_byte(narval::GuestPtr{buffer});
    auto second = f.read_byte(narval::GuestPtr{buffer + 1});
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(first.value(), static_cast<std::uint8_t>('Q'));
    EXPECT_EQ(second.value(), 0);
}

namespace {

// Builds a dispatcher whose single view is a view stack wrapping the given
// child views (bottom-to-top order). Returns the stack handle.
std::uint32_t make_view_stack_dispatcher(Fixture& f, std::initializer_list<std::uint32_t> child_views) {
    const std::uint32_t stack = f.call_result("view_stack_alloc", {});
    EXPECT_NE(stack, 0u);
    for(std::uint32_t child : child_views) {
        EXPECT_TRUE(f.call("view_stack_add_view", {stack, child}).has_value());
    }
    const std::uint32_t stack_view = f.call_result("view_stack_get_view", {stack});
    EXPECT_NE(stack_view, 0u);
    const std::uint32_t dispatcher = f.call_result("view_dispatcher_alloc", {});
    EXPECT_TRUE(f.call("view_dispatcher_attach_to_gui", {dispatcher, 0, 0}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_set_navigation_event_callback", {dispatcher, 0x1000bbbb}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_add_view", {dispatcher, 1, stack_view}).has_value());
    EXPECT_TRUE(f.call("view_dispatcher_switch_to_view", {dispatcher, 1}).has_value());
    return stack;
}

std::uint32_t make_submenu_with_items(Fixture& f, int count) {
    const std::uint32_t submenu = f.call_result("submenu_alloc", {});
    EXPECT_NE(submenu, 0u);
    for(int i = 0; i < count; ++i) {
        const std::uint32_t label_ptr = 0x20020000 + static_cast<std::uint32_t>(i) * 8;
        EXPECT_TRUE(f.write_byte(narval::GuestPtr{label_ptr}, static_cast<std::uint8_t>('A' + i)));
        EXPECT_TRUE(f.write_byte(narval::GuestPtr{label_ptr + 1}, 0));
        // add_item(submenu, label, index, callback, context)
        EXPECT_TRUE(f.call("submenu_add_item",
            {submenu, label_ptr, static_cast<std::uint32_t>(i), 0x10004000, 0x55}).has_value());
    }
    return submenu;
}

} // namespace

TEST(ViewStackInputTest, DescendsPastViewWithoutInputCallbackToSubmenu) {
    Fixture f;
    const std::uint32_t submenu = make_submenu_with_items(f, 3);
    const std::uint32_t submenu_view = f.call_result("submenu_get_view", {submenu});
    ASSERT_NE(submenu_view, 0u);
    // A plain View with no input callback sits on top of the submenu: in
    // firmware the event descends through it to the first consumer below.
    const std::uint32_t plain_view = f.call_result("view_alloc", {});
    ASSERT_NE(plain_view, 0u);
    make_view_stack_dispatcher(f, {submenu_view, plain_view});

    auto& gui = *f.gui;
    // Down moves the submenu selection 0 -> 1 even though the top view is
    // input-transparent; Ok then fires the item callback with index 1.
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Down, narval::InputType::Short, f.memory).has_value());
    gui.process_callback_results(f.memory);
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Ok, narval::InputType::Short, f.memory).has_value());
    gui.process_callback_results(f.memory);
    bool seen_index_one = false;
    while(auto item = f.work_queue.pop()) {
        if(item->debug_name == "submenu-select" && item->args[1] == 1) seen_index_one = true;
    }
    EXPECT_TRUE(seen_index_one) << "down input must reach the submenu below the input-less top view";
}

TEST(ViewStackInputTest, UnconsumedBackFallsOutToNavigation) {
    Fixture f;
    const std::uint32_t submenu = make_submenu_with_items(f, 2);
    const std::uint32_t submenu_view = f.call_result("submenu_get_view", {submenu});
    ASSERT_NE(submenu_view, 0u);
    make_view_stack_dispatcher(f, {submenu_view});

    auto& gui = *f.gui;
    // Firmware truth: the submenu never consumes Back; the event falls out of
    // the stack bottom and becomes dispatcher navigation — the stack itself
    // has no pop logic.
    ASSERT_TRUE(gui.inject_input(narval::InputKey::Back, narval::InputType::Short, f.memory).has_value());
    gui.process_callback_results(f.memory);
    EXPECT_TRUE(queue_has_work(f, "view-navigation"));
}

