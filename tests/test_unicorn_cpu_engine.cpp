#include <gtest/gtest.h>

#ifdef NARVAL_WITH_UNICORN

#include <array>
#include <narval/cpu/unicorn_cpu_engine.h>

namespace {

using narval::CpuContext;
using narval::GuestPtr;
using narval::MemoryPermission;
using narval::RunBudget;
using narval::RunStopReason;
using narval::UnicornCpuEngine;

constexpr GuestPtr code_base{0x10000000};
constexpr GuestPtr stack_base{0x30000000};
constexpr std::uint32_t stop_pc = 0x00008000;

struct EngineFixture {
    static std::unique_ptr<UnicornCpuEngine> make() {
        auto engine = UnicornCpuEngine::create();
        EXPECT_TRUE(engine) << engine.error().message;
        return std::move(engine.value());
    }
};

TEST(UnicornCpuEngineTest, MemoryAdapterPreservesMappedPageSemantics) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);

    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(code_base, 16, MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute, "code"));
    const std::array<std::byte, 4> bytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    ASSERT_TRUE(memory.write(code_base, bytes));
    auto read = memory.read(code_base, bytes.size());
    ASSERT_TRUE(read) << read.error().message;
    EXPECT_EQ(read.value(), std::vector<std::byte>(bytes.begin(), bytes.end()));
    // uc_mem_map is page-granular: the slack inside the mapped page is
    // guest-visible (guest loads/stores succeed there), so the host adapter
    // reports and serves it too. The true unmapped boundary is the page end.
    EXPECT_TRUE(memory.is_mapped(code_base + 16));
    EXPECT_TRUE(memory.is_mapped(code_base + 0xfff));
    EXPECT_FALSE(memory.is_mapped(code_base + 0x1000));
    auto slack = memory.read(code_base + 16, 4);
    ASSERT_TRUE(slack) << slack.error().message;
    EXPECT_EQ(slack.value(), std::vector<std::byte>(4, std::byte{0}));

    ASSERT_TRUE(memory.protect(code_base, 16, MemoryPermission::Read | MemoryPermission::Execute));
    EXPECT_FALSE(memory.write(code_base, bytes));
    ASSERT_TRUE(memory.unmap(code_base, 16));
    EXPECT_FALSE(memory.is_mapped(code_base));
}

TEST(UnicornCpuEngineTest, CapturesAndRestoresGeneralRegisters) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);

    CpuContext context;
    context.r[0] = 0x11111111;
    context.r[7] = 0x77777777;
    context.r[12] = 0x12121212;
    context.sp = 0x30001000;
    context.lr = stop_pc | 1u;
    context.pc = code_base.value | 1u;
    ASSERT_TRUE(engine->restore(context));

    auto captured = engine->capture();
    ASSERT_TRUE(captured) << captured.error().message;
    EXPECT_EQ(captured.value().r[0], context.r[0]);
    EXPECT_EQ(captured.value().r[7], context.r[7]);
    EXPECT_EQ(captured.value().r[12], context.r[12]);
    EXPECT_EQ(captured.value().sp, context.sp);
    EXPECT_EQ(captured.value().lr, context.lr);
    EXPECT_EQ(captured.value().pc, code_base.value);
}

TEST(UnicornCpuEngineTest, ExecutesSyntheticThumbFunctionToReturnAddress) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);

    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(code_base, 16, MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute, "code"));
    ASSERT_TRUE(memory.map(stack_base, 4096, MemoryPermission::Read | MemoryPermission::Write, "stack"));

    const std::array<std::byte, 8> program{
        std::byte{0x05}, std::byte{0x20}, // movs r0, #5
        std::byte{0x07}, std::byte{0x21}, // movs r1, #7
        std::byte{0x40}, std::byte{0x18}, // adds r0, r0, r1
        std::byte{0x70}, std::byte{0x47}, // bx lr
    };
    ASSERT_TRUE(memory.write(code_base, program));
    ASSERT_TRUE(memory.protect(code_base, 16, MemoryPermission::Read | MemoryPermission::Execute));

    CpuContext context;
    context.sp = stack_base.value + 4096;
    context.lr = stop_pc | 1u;
    context.pc = code_base.value | 1u;
    ASSERT_TRUE(engine->restore(context));

    RunBudget budget;
    budget.max_instructions = 16;
    budget.stop_pc = stop_pc;
    budget.has_stop_pc = true;
    auto outcome = engine->run_slice(budget);
    ASSERT_TRUE(outcome) << outcome.error().message;
    EXPECT_EQ(outcome.value().reason, RunStopReason::Finished)
        << narval::to_string(outcome.value().reason) << " pc=0x" << std::hex << outcome.value().pc
        << " diagnostic=" << outcome.value().diagnostic.value_or("");

    auto captured = engine->capture();
    ASSERT_TRUE(captured) << captured.error().message;
    EXPECT_EQ(captured.value().r[0], 12u);
}

TEST(UnicornCpuEngineTest, BoundedSliceStopsAtInstructionBudget) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);

    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(code_base, 16, MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute, "code"));
    const std::array<std::byte, 2> loop{std::byte{0xfe}, std::byte{0xe7}}; // b .
    ASSERT_TRUE(memory.write(code_base, loop));

    CpuContext context;
    context.sp = stack_base.value + 4096;
    context.pc = code_base.value | 1u;
    ASSERT_TRUE(engine->restore(context));

    RunBudget budget;
    budget.max_instructions = 10;
    auto outcome = engine->run_slice(budget);
    ASSERT_TRUE(outcome) << outcome.error().message;
    EXPECT_EQ(outcome.value().reason, RunStopReason::BudgetExhausted);
    EXPECT_EQ(outcome.value().instructions_executed, 10u);
}

TEST(UnicornCpuEngineTest, StopsBeforeExecutingApiThunk) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);

    constexpr GuestPtr thunk_base{0x60000000};
    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(thunk_base, 8, MemoryPermission::Read | MemoryPermission::Execute, "thunk"));
    ASSERT_TRUE(engine->set_api_thunk_region(thunk_base, 8));

    CpuContext context;
    context.sp = stack_base.value + 4096;
    context.pc = thunk_base.value | 1u;
    ASSERT_TRUE(engine->restore(context));

    RunBudget budget;
    budget.max_instructions = 8;
    auto outcome = engine->run_slice(budget);
    ASSERT_TRUE(outcome) << outcome.error().message;
    EXPECT_EQ(outcome.value().reason, RunStopReason::ApiThunkHit)
        << narval::to_string(outcome.value().reason) << " pc=0x" << std::hex << outcome.value().pc
        << " diagnostic=" << outcome.value().diagnostic.value_or("")
        << " instructions=" << outcome.value().instructions_executed;
    EXPECT_EQ(outcome.value().pc, thunk_base.value);
}

} // namespace

#endif

// In-hook fast dispatch, engine level: the handler runs inside the code hook,
// r0/lr write-back redirects execution past the thunk body, and the fallback
// path (handled=false) preserves the classic emu_stop contract. These tests
// pin the wiring the session's fast path depends on — the redirect semantics
// themselves are pinned by test_hook_pc_redirect_probe.cpp.
TEST(UnicornCpuEngineTest, FastThunkHandlerRunsInHookAndRedirects) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);
    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(code_base, 0x100, MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute, "code"));
    ASSERT_TRUE(memory.map(GuestPtr{stack_base.value}, 0x1000, MemoryPermission::Read | MemoryPermission::Write, "stack"));

    // movs r0,#7 ; bl thunk ; nop-loop. thunk body: movs r0,#99 ; bx lr —
    // if the redirect loses, r0 ends up 99; correct fast path yields 111.
    // bl encoding (thumb): target = (instr + 4) + imm32, imm32/2 split
    // imm10:imm11 with S=0,J1=1,J2=1 for small positive offsets.
    const std::uint32_t bl_at = code_base.value + 2;
    const std::uint32_t thunk_at = code_base.value + 0x40;
    const std::uint32_t imm32 = thunk_at - (bl_at + 4);
    const std::uint32_t imm11 = (imm32 >> 1) & 0x7ff;
    const std::uint16_t first = 0xf000;
    const std::uint16_t second = static_cast<std::uint16_t>(0xf800 | imm11);
    std::array<std::byte, 0x50> code{};
    code[0] = std::byte{0x07}; code[1] = std::byte{0x20};  // movs r0,#7
    code[2] = std::byte{static_cast<std::uint8_t>(first & 0xff)};
    code[3] = std::byte{static_cast<std::uint8_t>(first >> 8)};
    code[4] = std::byte{static_cast<std::uint8_t>(second & 0xff)};
    code[5] = std::byte{static_cast<std::uint8_t>(second >> 8)};
    code[6] = std::byte{0x00}; code[7] = std::byte{0xbf};  // nop
    code[8] = std::byte{0xfd}; code[9] = std::byte{0xe7};  // b -4 (nop loop)
    code[0x40] = std::byte{0x63}; code[0x41] = std::byte{0x20};  // thunk: movs r0,#99
    code[0x42] = std::byte{0x70}; code[0x43] = std::byte{0x47};  // bx lr
    ASSERT_TRUE(memory.write(code_base, code));

    const std::uint32_t thunk_window = 0x200;
    ASSERT_TRUE(engine->set_api_thunk_region(GuestPtr{code_base.value + 0x40}, thunk_window));

    bool handler_called = false;
    std::uint32_t seen_r0 = 0;
    engine->set_fast_thunk_handler([&](const narval::ThunkFastRegs& regs) {
        narval::FastThunkResult out;
        handler_called = true;
        seen_r0 = regs.r[0];
        out.handled = true;
        out.r0 = 111;
        return out;
    });

    CpuContext context;
    context.sp = stack_base.value + 0x800;
    context.lr = stop_pc | 1u;
    context.pc = code_base.value | 1u;
    ASSERT_TRUE(engine->restore(context));

    RunBudget budget;
    budget.max_instructions = 40;
    budget.stop_pc = stop_pc;
    budget.has_stop_pc = true;
    auto run = engine->run_slice(budget);
    ASSERT_TRUE(run) << run.error().message;
    EXPECT_TRUE(handler_called);
    EXPECT_EQ(seen_r0, 7u);
    // Execution must NOT have stopped at the thunk — the nop loop consumed
    // the remaining budget.
    EXPECT_NE(run.value().reason, RunStopReason::ApiThunkHit);
    auto captured = engine->capture();
    ASSERT_TRUE(captured);
    EXPECT_EQ(captured.value().r[0], 111u) << "r0=99 means thunk body executed past redirect; r0=7 means no write-back";
}

TEST(UnicornCpuEngineTest, FastThunkFallbackStopsLikeClassicPath) {
    auto engine = EngineFixture::make();
    ASSERT_NE(engine, nullptr);
    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(code_base, 0x100, MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute, "code"));
    ASSERT_TRUE(memory.map(GuestPtr{stack_base.value}, 0x1000, MemoryPermission::Read | MemoryPermission::Write, "stack"));

    const std::uint32_t bl_at = code_base.value + 2;
    const std::uint32_t thunk_at = code_base.value + 0x40;
    const std::uint32_t imm32 = thunk_at - (bl_at + 4);
    const std::uint32_t imm11 = (imm32 >> 1) & 0x7ff;
    const std::uint16_t first = 0xf000;
    const std::uint16_t second = static_cast<std::uint16_t>(0xf800 | imm11);
    std::array<std::byte, 0x50> code{};
    code[0] = std::byte{0x07}; code[1] = std::byte{0x20};
    code[2] = std::byte{static_cast<std::uint8_t>(first & 0xff)};
    code[3] = std::byte{static_cast<std::uint8_t>(first >> 8)};
    code[4] = std::byte{static_cast<std::uint8_t>(second & 0xff)};
    code[5] = std::byte{static_cast<std::uint8_t>(second >> 8)};
    code[6] = std::byte{0x00}; code[7] = std::byte{0xbf};
    code[8] = std::byte{0xfd}; code[9] = std::byte{0xe7};
    code[0x40] = std::byte{0x70}; code[0x41] = std::byte{0x47};  // bx lr
    ASSERT_TRUE(memory.write(code_base, code));

    ASSERT_TRUE(engine->set_api_thunk_region(GuestPtr{code_base.value + 0x40}, 0x200));
    engine->set_fast_thunk_handler([](const narval::ThunkFastRegs&) {
        return narval::FastThunkResult{};  // handled=false — fall back
    });

    CpuContext context;
    context.sp = stack_base.value + 0x800;
    context.lr = stop_pc | 1u;
    context.pc = code_base.value | 1u;
    ASSERT_TRUE(engine->restore(context));

    RunBudget budget;
    budget.max_instructions = 40;
    budget.stop_pc = stop_pc;
    budget.has_stop_pc = true;
    auto run = engine->run_slice(budget);
    ASSERT_TRUE(run) << run.error().message;
    EXPECT_EQ(run.value().reason, RunStopReason::ApiThunkHit);
    EXPECT_EQ(run.value().pc & ~1u, thunk_at);
}
