#include <gtest/gtest.h>

#ifdef NARVAL_WITH_UNICORN

#include <array>
#include <cstddef>
#include <fstream>
#include <narval/api/api_catalog.h>
#include <narval/api/api_dispatcher.h>
#include <narval/api/api_import_layout.h>
#include <narval/application/runtime_catalog.h>
#include <narval/cpu/unicorn_cpu_engine.h>
#include <narval/runtime/guest_work_queue.h>
#include <narval/runtime/runtime_session.h>
#include <vector>

// Internal seam: HostSyncInvoker is application-layer implementation, not
// public api — the test target adds core/src to its include path.
#include <application/host_sync_invoker.h>

namespace {

using narval::ApiDispatcher;
using narval::ApiInvocation;
using narval::ApiResolutionMode;
using narval::ApiSymbolKind;
using narval::CpuContext;
using narval::FapLoadOptions;
using narval::GuestPtr;
using narval::GuestWorkQueue;
using narval::HostSyncInvoker;
using narval::MemoryPermission;
using narval::Result;
using narval::RuntimeSession;
using narval::UnicornCpuEngine;
using narval::WaitDescriptor;
using narval::WaitReason;

std::vector<std::byte> read_fixture(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if(!in) return {};
    std::vector<std::byte> out;
    char ch;
    while(in.get(ch)) out.push_back(static_cast<std::byte>(ch));
    return out;
}

// Hand-assembled Thumb-2 snippets (clang -target armv7m-none-eabi
// -mcpu=cortex-m4). Both take a pointer to a shared parameter block in r0:
//   [0]  = blocking api thunk address | 1
//   [4]  = result cell pointer
//   [8]  = frame magic constant
//   [12] = snippet A entry-sp record
//   [16] = snippet B entry-sp record
//
// Snippet A records its entry sp, parks the magic value in its private stack
// frame, then calls the blocking api. After the wait satisfies and the
// detached continuation resumes, it RELOADS the magic from the stack frame
// memory (not from a register) and publishes it to the result cell — so the
// value is correct only if the suspended frame memory survived untouched:
//
//   mov  r5, sp               str  r5, [r0, #12]
//   push {r4, r5, r6, lr}     mov  r6, r0
//   sub  sp, #0x18            ldr  r4, [r6, #8]
//   str  r4, [sp, #8]         movs r0, #0 / movs r1, #0 / movs r2, #0
//   ldr  r3, [r6]             blx  r3
//   ldr  r0, [sp, #8]         ldr  r1, [r6, #4]
//   str  r0, [r1]             add  sp, #0x18
//   pop  {r4, r5, r6, pc}
constexpr std::array<std::byte, 34> snippet_a_bytes{
    std::byte{0x6d}, std::byte{0x46}, std::byte{0xc5}, std::byte{0x60},
    std::byte{0x70}, std::byte{0xb5}, std::byte{0x06}, std::byte{0x46},
    std::byte{0x86}, std::byte{0xb0}, std::byte{0xb4}, std::byte{0x68},
    std::byte{0x02}, std::byte{0x94}, std::byte{0x00}, std::byte{0x20},
    std::byte{0x00}, std::byte{0x21}, std::byte{0x00}, std::byte{0x22},
    std::byte{0x33}, std::byte{0x68}, std::byte{0x98}, std::byte{0x47},
    std::byte{0x02}, std::byte{0x98}, std::byte{0x71}, std::byte{0x68},
    std::byte{0x08}, std::byte{0x60}, std::byte{0x06}, std::byte{0xb0},
    std::byte{0x70}, std::byte{0xbd},
};

// Snippet B records its entry sp, then clobbers the full 2048 bytes below
// its entry sp with 0xdeadbeef — exactly what any deep same-depth nested
// invocation does to the buffer it is handed:
//
//   mov  r4, r0               mov  r5, sp
//   str  r5, [r4, #16]        movw r3, #0xbeef / movt r3, #0xdead
//   movw r2, #0x800           sub.w r1, r5, r2
// loop: str r3, [r1], #4      cmp  r1, r5
//   blo  loop                 movs r0, #0
//   bx   lr
constexpr std::array<std::byte, 34> snippet_b_bytes{
    std::byte{0x04}, std::byte{0x46}, std::byte{0x6d}, std::byte{0x46},
    std::byte{0x25}, std::byte{0x61}, std::byte{0x4b}, std::byte{0xf6},
    std::byte{0xef}, std::byte{0x63}, std::byte{0xcd}, std::byte{0xf6},
    std::byte{0xad}, std::byte{0x63}, std::byte{0x40}, std::byte{0xf6},
    std::byte{0x00}, std::byte{0x02}, std::byte{0xa5}, std::byte{0xeb},
    std::byte{0x02}, std::byte{0x01}, std::byte{0x41}, std::byte{0xf8},
    std::byte{0x04}, std::byte{0x3b}, std::byte{0xa9}, std::byte{0x42},
    std::byte{0xfb}, std::byte{0xd3}, std::byte{0x00}, std::byte{0x20},
    std::byte{0x70}, std::byte{0x47},
};

constexpr GuestPtr snippet_base{0x01000000};
constexpr std::uint32_t snippet_a_offset = 0x00;
constexpr std::uint32_t snippet_b_offset = 0x40;
constexpr std::uint32_t frame_magic = 0xc0ffee11u;

// Regression test for the stack-slot retirement bug in HostSyncInvoker:
// when a nested invocation blocks and is converted into a resumable work
// item, the private stack buffer holding the suspended continuation's frames
// must be retired — the slot must receive a fresh replacement. The bug wrote
// the replacement into stacks[depth] AFTER depth was already incremented, so
// the consumed slot kept the live frames and the next same-depth invoke_sync
// reused that buffer, clobbering the suspended continuation (pc=0 crashes).
TEST(HostSyncInvokerTest, BlockingConversionRetiresSuspendedStackBuffer) {
    auto engine_result = UnicornCpuEngine::create();
    ASSERT_TRUE(engine_result) << engine_result.error().message;
    auto engine = std::move(engine_result.value());

    auto catalog_result = narval::build_runtime_catalog();
    ASSERT_TRUE(catalog_result) << catalog_result.error().message;
    auto catalog = std::move(catalog_result.value());

    // A bare dispatcher: every furi_message_queue_get call blocks on an empty
    // queue, everything else falls through to the benign stub. No services —
    // the blocking/satisfaction machinery is driven by the test itself.
    ApiDispatcher dispatcher;
    dispatcher.set_fallback_handler([](ApiInvocation& invocation) {
        invocation.set_result_u32(0);
        return Result<void>::success();
    });
    auto registered = dispatcher.register_handler(
        "furi_message_queue_get",
        [](ApiInvocation& invocation) -> Result<void> {
            invocation.request_block(
                WaitDescriptor{WaitReason::MessageQueueEmpty, 0, std::nullopt}, 0);
            return Result<void>::success();
        });
    ASSERT_TRUE(registered) << registered.error().message;

    const auto bytes = read_fixture(NARVAL_TEST_DATA_DIR "/tetris.fap");
    ASSERT_FALSE(bytes.empty());

    FapLoadOptions load_options;
    load_options.resolution_mode = ApiResolutionMode::Lenient;
    auto session_result = RuntimeSession::create(
        bytes, *engine, engine->memory(), catalog, dispatcher, load_options);
    ASSERT_TRUE(session_result) << session_result.error().message;
    auto session = std::move(session_result.value());

    GuestWorkQueue work_queue;
    session->set_guest_work_queue(work_queue);

    bool wait_satisfied = false;
    session->wait_satisfier =
        [&wait_satisfied](const WaitDescriptor&, CpuContext&) -> std::optional<std::uint32_t> {
        if(!wait_satisfied) return std::nullopt;
        return 0u;
    };

    // The tetris image imports furi_message_queue_get; its thunk is the
    // blocking call target for snippet A.
    std::uint32_t thunk_address = 0;
    for(const auto& placement : session->image().api_import_plan.placements) {
        if(placement.name == "furi_message_queue_get" && placement.kind == ApiSymbolKind::Function) {
            thunk_address = placement.resolved_address.value;
            break;
        }
    }
    ASSERT_NE(thunk_address, 0u) << "furi_message_queue_get thunk missing from import plan";

    auto& memory = engine->memory();
    ASSERT_TRUE(memory.map(
        snippet_base, 4096,
        MemoryPermission::Read | MemoryPermission::Write | MemoryPermission::Execute,
        "test-snippets"));
    ASSERT_TRUE(memory.write(snippet_base + snippet_a_offset, snippet_a_bytes));
    ASSERT_TRUE(memory.write(snippet_base + snippet_b_offset, snippet_b_bytes));

    // Parameter block in the guest heap, layout documented at the snippets.
    auto param_block = session->heap().allocate(32, 8);
    ASSERT_TRUE(param_block) << param_block.error().message;
    const GuestPtr param = param_block.value();
    const GuestPtr result_cell{param.value + 20};
    ASSERT_TRUE(memory.write_u32(GuestPtr{param.value + 0}, thunk_address | 1u));
    ASSERT_TRUE(memory.write_u32(GuestPtr{param.value + 4}, result_cell.value));
    ASSERT_TRUE(memory.write_u32(GuestPtr{param.value + 8}, frame_magic));
    ASSERT_TRUE(memory.write_u32(GuestPtr{param.value + 12}, 0));
    ASSERT_TRUE(memory.write_u32(GuestPtr{param.value + 16}, 0));
    ASSERT_TRUE(memory.write_u32(result_cell, 0));

    HostSyncInvoker invoker;
    invoker.session = session.get();

    // Depth-0 invocation of snippet A: it blocks inside the api call and is
    // converted into a resumable work item. Its private stack frames must
    // remain live in the buffer the invocation started on.
    auto invoked_a = invoker.invoke_sync(
        snippet_base.value + snippet_a_offset, {param.value, 0, 0, 0}, 1);
    ASSERT_TRUE(invoked_a) << invoked_a.error().message;
    ASSERT_FALSE(work_queue.empty()) << "blocking invocation was not converted to guest work";

    // Next same-depth invocation: snippet B fills whichever buffer it is
    // handed with trash. If the conversion above failed to retire the
    // suspended buffer, B executes on the very memory A's frames live in.
    auto invoked_b = invoker.invoke_sync(
        snippet_base.value + snippet_b_offset, {param.value, 0, 0, 0}, 1);
    ASSERT_TRUE(invoked_b) << invoked_b.error().message;

    // The invariant directly: the two invocations must not share a stack
    // buffer. Entry sp is derived from the buffer top, so equal entry sps
    // prove the same buffer was reused while the continuation was suspended.
    const auto sp_a = memory.read_u32(GuestPtr{param.value + 12});
    const auto sp_b = memory.read_u32(GuestPtr{param.value + 16});
    ASSERT_TRUE(sp_a);
    ASSERT_TRUE(sp_b);
    EXPECT_NE(sp_a.value(), sp_b.value())
        << "post-conversion invocation reused the suspended context's stack buffer";

    // One pump with the wait unsatisfied — the continuation must stay parked.
    auto parked = session->pump_guest_work(100000);
    ASSERT_TRUE(parked);
    ASSERT_TRUE(parked.value());

    // Satisfy the wait and drain the queue: snippet A resumes past the
    // blocking call, reloads its frame slot and publishes it.
    wait_satisfied = true;
    for(int i = 0; i < 16; ++i) {
        auto pumped = session->pump_guest_work(100000);
        ASSERT_TRUE(pumped) << pumped.error().message;
        if(!pumped.value()) break;
    }
    EXPECT_TRUE(work_queue.empty());

    // The behavioral payload: the reloaded frame magic must equal what
    // snippet A parked before blocking. With the slot-retirement bug the
    // memory was overwritten by snippet B's 0xdeadbeef fill.
    const auto reloaded = memory.read_u32(result_cell);
    ASSERT_TRUE(reloaded);
    EXPECT_EQ(reloaded.value(), frame_magic)
        << "suspended continuation's stack frame was clobbered by the next same-depth invocation";

    (void)memory.unmap(snippet_base, 4096);
}

} // namespace

#endif // NARVAL_WITH_UNICORN
