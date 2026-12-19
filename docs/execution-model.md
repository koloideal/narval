# Execution model

How Narval runs guest code: the CPU engine and its hook architecture, the
slice loop, blocking continuations, green threads, the work queue,
synchronous guest invocation, timers and virtual time. This is the heart of
the runtime — read it before touching anything in `core/runtime`,
`core/cpu`, or the pump logic in `runtime_host.cpp`.

## Contents

1. [The shape of execution](#1-the-shape-of-execution)
2. [The CPU engine and the hook architecture](#2-the-cpu-engine-and-the-hook-architecture)
3. [The instruction-hook cost investigation](#3-the-instruction-hook-cost-investigation)
4. [The slice loop inside `execute_context`](#4-the-slice-loop-inside-execute_context)
5. [Blocking continuations](#5-blocking-continuations)
6. [The pump loop](#6-the-pump-loop)
7. [Green threads](#7-green-threads)
8. [The guest work queue](#8-the-guest-work-queue)
9. [Synchronous guest invocation (`invoke_sync`)](#9-synchronous-guest-invocation-invoke_sync)
10. [Mutex handoff and waiter satisfaction](#10-mutex-handoff-and-waiter-satisfaction)
11. [Timers and virtual time](#11-timers-and-virtual-time)
12. [Input event synthesis](#12-input-event-synthesis)
13. [Android pump driving](#13-android-pump-driving)
14. [Corruption signatures and guard rails](#14-corruption-signatures-and-guard-rails)

---

## 1. The shape of execution

There is exactly one native thread executing guest code per runtime (the
"pump thread" on Android, the main thread in the CLI). All guest execution —
the application entry point, worker threads, timer callbacks, input
callbacks, draw callbacks — is timeshared onto that one thread in bounded
slices. Guest threads are **green threads**: execution contexts the runtime
schedules cooperatively, not host threads. This is the central invariant of
the project and it is not negotiable as a "temporary" simplification:

- no host thread per guest `furi_thread` as a base model;
- any blocking API call is a suspension point: capture the CPU context,
  record the continuation, mark the context blocked, leave CPU execution,
  and resume later by writing the return value into guest registers;
- input callbacks, timer callbacks, thread bodies, draw callbacks are all
  separate guest execution contexts;
- every context runs with a bounded instruction budget for cooperative
  preemption;
- `furi_delay_*` consumes virtual time, never host sleep.

Why so strict: Flipper applications freely create threads, park in message
queues, and expect firmware-style preemptive scheduling semantics. Emulating
that with real host threads per guest thread produces un-debuggable races
against the single-threaded Unicorn instance and against host service state
that was never designed for concurrency. The green-thread model makes all
interleavings explicit, bounded, and reproducible — a bug reproduces in the
CLI exactly as it did on the phone.

## 2. The CPU engine and the hook architecture

The Unicorn adapter (`core/src/cpu/unicorn_cpu_engine.cpp`) opens a Cortex-M4
M-class Thumb instance and registers exactly two hooks:

- **one `UC_HOOK_CODE`** — fires before every instruction. It does four
  things, in order of cost: increment the exact instruction counter, enforce
  the slice budget (`uc_emu_stop` when the count reaches the budget),
  maintain diagnostics (PC sampling ring, flow ring, poll watchpoints), and
  detect entry into the API thunk window — stop reason `ApiThunkHit` with
  the exact thunk address.
- **one `UC_HOOK_MEM_INVALID`** — event-driven memory fault observation.
  Records fault address/size/direction and returns `false` so the fault
  actually stops emulation.

Thunk detection is **pre-execution**: the code hook fires when the PC enters
the thunk window (`0x60000000` neighborhood, extended over the whole
+256 MB plugin region), before the thunk's bytes execute. The thunk memory
itself contains `udf #0` instructions, so if the hook path ever breaks, the
backup is a hard `UC_ERR_INSN_INVALID` fault with PC exactly at the thunk
entry — verified experimentally. Detection is therefore defense-in-depth,
not a single point of failure.

### Budgeting is exact

`uc_emu_start`'s own count parameter is **always passed as 0**, and the
budget is enforced by the engine's own hook. The reason is measured, not
aesthetic — see the next section. Consequences:

- instruction counts are exact to the instruction, which makes slice
  accounting, statistics, and budget carry-over honest;
- the stop happens *before* the budget-crossing instruction executes, so a
  resumed context never re-executes or skips anything.

### Register capture/restore is batched — and mostly skipped

Every API dispatch and every context switch captures or restores the full
register file. Naively that is ~100 individual qemu register operations per
dispatch cycle (r0-r15, xpsr, fp registers, in each direction). The engine
uses `uc_reg_read_batch`/`uc_reg_write_batch` — four batch calls per cycle
(core + fp, each direction). Measured on the io-heavy reference workload
(mode7_demo, ~2800 `storage_file_read` calls per slice): −16% wall time.

Restore is additionally **selective**: qemu state persists across
`uc_emu_start`/`uc_emu_stop`, so when the caller passes the capture taken at
dispatch entry as a baseline, restore writes back only the registers the
handler actually changed — typically just r0. The fp bank, the widest
crossing of the cycle, almost never differs and its write batch is skipped
entirely. Context switches pass no baseline and keep the full write.

### In-hook fast dispatch

The stop/start cycle itself was the residual cost the paragraph above used
to call architectural — it isn't. The unicorn semantics that make it
avoidable are pinned by `tests/test_hook_pc_redirect_probe.cpp`: a pc write
inside `UC_HOOK_CODE` wins over the remaining instructions of the current
translation block (when written with the thumb bit set), so execution can
be redirected to `lr` from inside the hook and the thunk body never runs.

For allowlisted APIs the handler therefore runs **inside the hook**: the
engine batch-reads only r0-r3/sp/lr, the session builds the invocation on a
scratch context, the handler completes, r0 (and r1 for u64 results) is
written back, `pc = lr|1` — no `uc_emu_stop`, no full capture/restore, no
context copy. Measured (Release build, `narval bench`): mode7_demo 5.1 →
10.4M insn/s, tetris pumps 2427 → 4542/s.

Eligibility is conservative and explicit (`fast_eligible` in
`runtime_session.cpp`): integer-only arguments (the fp argument registers
are not captured in-hook, which is why printf-family is excluded — `%f`
would silently print zeros), no synchronous guest re-invocation, no writes
to registers beyond the r0/r1 result pair. **Blocking is not a disqualifier**:
when a fast-path handler arms a wait, the hook falls back to the classic
stop — the outcome travels in a session slot (`pending_fast_outcome_`) so
the handler never runs twice, and the wake bookkeeping is identical. The
slot is race-free by construction: emulation stops immediately after it is
filled, so no other dispatch can interleave.

The classic path remains for everything else — the stop/start cost there is
the measured price of correctness for handlers with fuller contracts.

### Bench discipline

`narval bench <fap> [seconds]` measures wall-clock throughput in a tight
pump loop (slice-scaled instruction counting masks real throughput) and
honors `NARVAL_INPUT_SCRIPT` — menu-bound renderers only reach their hot
paths after navigation, so keyless benchmarks measure the wrong workload.
The `NARVAL_PERF` per-dispatch chrono instrumentation distorts Release
builds heavily (observer effect at hundreds of thousands of dispatches per
second); trust only the bench line. And measure in a Release tree only —
Debug qemu translation is ~7x slower, see development.md.

## 3. The instruction-hook cost investigation

This decision inverted once already on the strength of measurement, so the
measurements are recorded here in full. Stand: thumb tight loop, Cortex-M4,
same binary, instruction/sec:

| Configuration | Throughput |
|---|---|
| no hooks at all | ~90M insn/s |
| **one** user `UC_HOOK_CODE`, count=0 | **93–110M insn/s** — no measurable tax |
| **two** per-instruction hooks | **37–40M insn/s** — the real mechanism |
| one `UC_HOOK_BLOCK` | 88.7M insn/s |
| `UC_HOOK_MEM_INVALID` present | no tax (event-driven) |

The original belief — "the per-instruction hook inherently costs 2.3x" —
was wrong attribution. The actual mechanism: `uc_emu_start` with a nonzero
count parameter internally registers a **hidden second `UC_HOOK_CODE`**
(`hook_count_cb` in uc.c). The user hook plus the hidden count hook make a
pair, and the *pair* is what halts qemu's translation-block chaining and
costs 2.4x. A single per-instruction hook is nearly free because qemu still
JITs whole blocks and the hook fires cheaply per instruction boundary.

**Current architecture**: exactly one `UC_HOOK_CODE`, exact per-instruction
counting, pre-execution thunk detection, budget enforcement inside the hook.
The count parameter is always 0. **Never add a second `UC_HOOK_CODE` or
`UC_HOOK_INSN` without measuring the pair** — the tax returns in full.

A block-hook design (counting instructions per translation block) was
evaluated and rejected: qemu's TB chaining makes block boundaries
unpredictable, so counts become approximate, and thunk detection becomes
post-hoc rather than pre-execution. Exactness won.

## 4. The slice loop inside `execute_context`

`RuntimeSession::execute_context` (`core/src/runtime/runtime_session.cpp`)
is the inner cycle every context goes through:

```text
while budget remains:
    cpu->restore(context)            # full register file, batched
    run_slice(stop_pc = magic_return)
    cpu->capture(context)            # batched
    switch stop reason:
      Finished        -> context hit magic return; r0 is the return value
      BudgetExhausted -> Suspended; resume next pump exactly here
      ApiThunkHit     -> dispatch the API call, loop again
      anything else   -> fault: build diagnostic, fail the slice
```

The diagnostic path is deliberately rich: memory faults report the exact
address/size/direction, the nearest API variable placement below the fault
address (catches reads past the end of backing objects), and a rolling
**execution trail** — the last 24 labeled (pc/sp/lr) records, one per slice
entry and one per API dispatch. When a guest dies deep inside its own code,
the trail is usually the difference between a five-minute and a five-hour
bisect.

## 5. Blocking continuations

When an API implementation decides the call cannot complete now — empty
message queue, locked mutex, pending delay, `view_dispatcher_run` — it does
not block. It returns `block_requested` with a `WaitDescriptor` (reason,
object handle, timeout) and the runtime:

1. captures the exact CPU context at the thunk boundary (r0-r3 already hold
   the call arguments — they are part of the capture);
2. marks the context blocked with the wait descriptor;
3. exits CPU execution entirely;
4. later, when a satisfier completes the wait, writes the completion result
   into the captured registers per the API's return contract and resumes
   the context exactly after the thunk call.

The critical correctness rule: **every wait-satisfaction implementation
checks `wait.reason` first and returns empty for foreign reasons.** An
engaged-but-wrong optional is not a miss — it is a false wakeup with a
corrupt result. The canonical regression: `try_satisfy_file_browser` once
woke `view_dispatcher_run` waits, and dispatcher applications exited within
two slices without drawing a single frame.

Timeouts are part of the wait model: `furi_message_queue_get(queue, &msg,
timeout)` with a finite timeout completes as `StatusErrorTimeout` when
virtual time expires, exactly as firmware.

## 6. The pump loop

`RuntimeHost::pump_once(max_instructions)` is the unit of progress, in this
exact order (verified against the source):

1. **Guest work items first** — up to `work_items_per_pump` pending callback
   invocations, each with `callback_instruction_budget`. They run first
   because they are the producers: input events, timer expirations and
   custom events are what can unblock everything else.
2. **Callback result processing** — input consumption and navigation
   decisions drive the view dispatcher state machine before any wait
   satisfaction is evaluated.
3. **Cooperative thread scheduling** — every live furi thread gets a bounded
   slice (1500 instructions). Blocked threads are first checked against
   their wait; threads never before run get their context initialized here
   (stack allocated on first execution, pc = entry, lr = magic return,
   sp = stack top, r0 = context argument). A thread that faults is retired
   with a stderr diagnostic — faults are never silently swallowed, because
   silent re-execution once hid an entire crash class in an invisible loop.
4. **Main-context wait satisfaction** — if the entry-point context is
   blocked, evaluate its wait against furi first, then gui, then the file
   browser satisfier, in that order.
5. **GUI orchestration, unconditionally** — `pump_redraw` runs on every pump
   regardless of guest state. Dispatcher applications spend their entire
   lifetime blocked inside `view_dispatcher_run`; gating the GUI on main
   context runnability would starve rendering forever. NFC and BT service
   pumps run here too, for the same reason: card events must flow while the
   app sits in its dispatcher.
6. **Main context slice** — unless blocked, the entry context runs with the
   pump's instruction budget.

`RuntimeSliceResult.work_done` reports whether anything executed (callbacks,
thread instructions, main instructions). Adapters use it for adaptive
sleeping — see §13. Thread instructions are accumulated into slice
statistics; worker threads are not invisible.

## 7. Green threads

`furi_thread_alloc_ex/start` create execution contexts, not host threads.
Semantics that matter:

- **argument order is firmware-exact** — `(name, stack_size, callback,
  context)`; reading entry out of the wrong register once started every
  worker thread at the address of its own name string, killing dozens of
  applications silently. This is the canonical "verify against firmware
  headers before implementing" precedent.
- threads are scheduled cooperatively within the pump — each live thread
  gets a bounded slice per pump, round-robin by map order;
- blocking joins are real: `furi_thread_join` suspends the joining context
  with `WaitReason::ThreadJoin` until the target finishes;
- thread-local state lives in the service (`live_threads()`), keyed by
  handle; the executing-thread handle is set around each slice so
  thread-aware APIs (`furi_thread_get_current` etc.) tell the truth.

## 8. The guest work queue

Callback invocations are not executed synchronously inside service code.
They are enqueued as `GuestWorkItem`s — `{target pc, args, debug name,
optional suspended context}` — and pumped by the scheduler loop. This is
what makes ordering deterministic and what makes blocking callbacks
resumable:

- a work item whose execution hits `BudgetExhausted` is re-enqueued with
  its captured context and resumes where it stopped;
- a work item whose execution blocks on a wait becomes a **suspended
  continuation**: the captured context travels with the item, its used
  stack window is copied out to host memory (`saved_stack`), and the item
  re-arms when the wait satisfies. On resume the stack window is written
  back before the context is restored.
- `finish` hooks (a `GuestWorkItem` completion callback) copy the
  framebuffer mirror back for draw items — see `gui.md`.

Because callback execution suspends and resumes across slice boundaries,
multimillion-instruction draw callbacks (software renderers) work: the
50k-instruction callback budget just means ~40 suspend/resume cycles per
frame. The stack copies are efficient — only the used window is copied, not
the whole stack page.

Work items optionally carry a `validate` hook — a lifetime gate evaluated
at dispatch time. The queue outlives the objects its callbacks reference
whenever teardown frees gui state with draws still queued: firmware
serializes removal through the owning thread, so a stale draw never fires
there, and the gate is what reproduces that invariant here. The observed
crash without it: an app frees its view port mid-teardown, the already
queued draw executes during a later `furi_delay_ms` yield, and the draw's
first `furi_mutex_acquire` touches the freed mutex — `furi_crash` inside
guest code. View-port draws validate against live attachment state;
dropping is silent because the frame simply never happened, exactly like
a removal that won the race on hardware.

## 9. Synchronous guest invocation (`invoke_sync`)

Some firmware APIs *call back into guest code synchronously* before
returning — `bt_profile_start` invokes the profile template's constructor,
`furi_hal_usb_set_config` invokes the interface's init callback, scene
manager enter/exit handlers are called from host dispatch. The rule,
established by painful precedent: **when firmware invokes a guest callback
synchronously, narval must invoke it synchronously too** (`invoke_sync`
through the `GuestInvoker` port) — never fabricate the result. Fabrication
leaves the guest's struct invariants unestablished: the early `bt_profile_start`
fabricated a generic struct instead of calling the constructor, and the
first `kb_press` died on a `furi_check` because the report buffers the
constructor allocates were never there.

`HostSyncInvoker` (internal header in `core/application/`) implements this
with private per-depth stacks (4 levels, 2048 bytes each), a 200k-per-slice
/ 2M-total budget cap, and full resumability for budget exhaustion. The
hard case is a nested invocation that *blocks*: the host stack frame of
`invoke_sync` itself is in the way, so true suspension is impossible. The
conversion: the captured context becomes a detached work item that completes
when the wait satisfies, and `invoke_sync` reports success early. This is
sound precisely because the dominant blocking cases — void scene
enter/exit handlers in modal file-browser flows — have no consumer of the
completion value.

**The stack-slot discipline** (regression-tested in
`test_host_sync_invoker.cpp`): when a nested context suspends, its private
stack frames must outlive the slot. The slot is handed a *fresh* buffer
before returning, and the replacement goes into `stacks[depth - 1]` — the
slot actually consumed, since `depth` was already incremented. Getting the
index wrong leaves the suspended frames exposed as the active slot; the
next same-depth invocation starts at the same stack top and clobbers the
continuation's entire return chain. Signature: unwind reads zeros,
pc=0/lr=0, sp in the heap region, stack zeroed — observed on-device in
bad_usb after a modal browser pick, invisible in the CLI because pump
interleaving differed.

Adjacent disciplines: a faulted thread is never silently re-initialized
(`context_initialized` is an explicit flag, never inferred from `pc == 0`),
and every resume path refuses to resume with `lr == 0` — a null lr is
always corruption, and jumping to null masks the cause as the effect.

## 10. Mutex handoff and waiter satisfaction

Mutex release **reserves ownership for a waiting waiter** — it does not
open a free-for-all. The satisfier's view of `!locked` is instantaneous;
a context that holds the mutex nearly all the time and re-acquires within
the same slice wins the race forever, and callback work items starve
permanently. Confirmed in microcity: the draw callback hung in
`furi_mutex_acquire`, all `view_port_update`s dropped, the queue never
drained. The implementation: release with waiters present keeps `locked =
true` and sets `handoff`; the satisfier grants the handoff waiter.

The same first principle applies everywhere: check `wait.reason` first;
the difference between "no answer" and "answer 0" is the difference between
a correct park and a corrupt wakeup.

## 11. Timers and virtual time

Virtual time is the runtime's clock; adapters advance it explicitly (CLI:
fixed 10ms per slice; Android: wall-clock-paced, frozen when paused).
Timers are created/started/stopped in the furi service; expiry collection
(`collect_expired_timers`) runs inside `advance_time`, and expired timer
callbacks enter the work queue as guest work items — they execute on the
runtime thread, never inline in the adapter.

`furi_thread_flags_wait` blocks with `WaitReason::EventFlag` on a shared
flag word; `furi_thread_flags_set` from a timer callback wakes it — the
mechanism real applications use for 1 Hz tickers.

**Known documented deviation**: compute-bound applications experience
stretched virtual time. One Game-of-Life generation is ~1.4M instructions,
~75 CLI slices, so wall-clock-paced virtual time flows much slower for the
app than on hardware. This distorts input-drop behavior in apps with
capacity-1 queues (gameoflife drops taps the hardware consumer would have
drained in microseconds). The delivery itself is byte-correct — verified by
queue hex dumps. It is a fidelity limitation of slice-based virtual time,
not an input pipeline bug.

## 12. Input event synthesis

Raw Press/Release edges do not reproduce hardware behavior. The firmware
input service runs a periodic 150 ms timer per pressed key: `InputTypeLong`
publishes at the second tick (300 ms), `InputTypeRepeat` on subsequent
ticks, and a release before the second tick publishes `InputTypeShort`
*before* `InputTypeRelease`. Many applications — including most menu logic —
react exclusively to Short/Repeat/Long and ignore bare Press.

`RuntimeHost` therefore owns an `InputPressModel`
(`core/src/application/input_press_model.cpp`): physical Press/Release
edges from adapters are tracked in virtual time, and logical events are
synthesized in `advance_time` and on release. Two further rules:

- the firmware gui queues *all* input events unconditionally before any
  routing — so input arriving before a consumer attaches (dispatcher or
  viewport of a slow-booting app) is not dropped: narval buffers up to 8
  events and replays them on pump until a route exists;
- widgets must implement firmware type filtering (activation/navigation on
  Short/Repeat, not Press) or one tap double-fires.

In the CLI input script a typeless token is a realistic tap (press +
release two slices apart); a hold is modeled with an explicit `:press`
token without auto-release. The two independent delivery pipelines — gui
routing vs `input_events` pubsub — are documented in `gui.md`.

## 13. Android pump driving

The Android runtime loop (`narval_jni.cpp:runtime_loop`) pumps
`pump_once(16000)` continuously on a native thread. Two numbers matter:

- **budget 16000** — raised from 4000. At ~90M insn/s pure emulation a
  16k slice is ~180 µs of input latency worst case — imperceptible — while
  quadrupling throughput per pump cycle.
- **adaptive sleep** — `sleep(1ms)` only when `work_done` is false. Before
  this, an unconditional 1ms sleep per iteration capped the pump at ~1000
  iterations/sec × 4000 instructions = **~4M insn/s ceiling for
  main-context compute** — single-digit fps for software renderers
  (flipcraft: millions of instructions per frame) regardless of emulation
  speed. This was the true bottleneck of the flipcraft class, not emulation
  throughput.
- **`std::this_thread::yield()`** — frame delivery to the UI uses a
  `try_lock` handoff; a pump thread that never yields starves the UI of
  frames even while the guest races ahead.

When paused (background), the pump freezes rather than letting virtual time
catch up in a burst — otherwise timers fire in a batch on return.

## 14. Corruption signatures and guard rails

Diagnostic signatures worth recognizing, each tied to a real incident:

| Signature | Meaning |
|---|---|
| memory fault read at tiny address (0x4, 0x8, index+offset) | inverted callback argument order — small integer (event/index) passed where the struct pointer belongs |
| pc=0, lr=0, sp in heap region, zeroed stack | clobbered suspended continuation frames — check invoke_sync stack-slot bookkeeping |
| pc = ASCII bytes (`0x6f63206b` = `"k co"`) | heap block recycled with stale content landed in a function-pointer slot — zero-fill policy violation or its exploitation |
| jump into `0xde01de`-ish bytes | a function thunk dereferenced as a struct — adjacent thunk `udf` bytes being executed; the app read a vtable slot from backing that was never materialized |
| fault address just past an API variable backing | struct backing too small or wrong layout — the diagnostic prints the nearest import name automatically |

Guard rails enforced in the scheduler itself: refuse to resume with lr=0;
never silently re-init faulted threads; trail recording on every slice and
dispatch; work items dropped (not crashed) when their suspended context is
corrupt, with a stderr diagnostic.
