# Narval — technical documentation

This document describes how Narval works internally: the execution model, the
loader, the firmware service layer, and the Android integration. It is written
for people who want to hack on the runtime, not for end users. The terse
invariant list lives in `AGENTS.md`; this is the long-form explanation behind
it.

## Contents

1. [What Narval is and is not](#1-what-narval-is-and-is-not)
2. [Execution model](#2-execution-model)
3. [Guest memory architecture](#3-guest-memory-architecture)
4. [ELF loading and relocation](#4-elf-loading-and-relocation)
5. [ABI boundary](#5-abi-boundary)
6. [The continuation architecture](#6-the-continuation-architecture)
7. [Input: two independent pipelines](#7-input-two-independent-pipelines)
8. [GUI services](#8-gui-services)
9. [Framebuffer and icons](#9-framebuffer-and-icons)
10. [Storage virtualization](#10-storage-virtualization)
11. [Android integration](#11-android-integration)
12. [Compatibility engineering](#12-compatibility-engineering)
13. [Diagnostic signatures](#13-diagnostic-signatures)

---

## 1. What Narval is and is not

Narval is an **HLE application runtime**, in the tradition of Wine or early
console emulators: the guest program's own machine code executes for real,
but everything it *calls into* — the firmware — is reimplemented at a high
level on the host.

The alternative — emulating the STM32WB55 with its interrupts, DMA, SPI buses
and radio cores, then booting the real Flipper firmware on top — was
considered and rejected. It costs an order of magnitude more engineering and
buys nothing for the target use case: Flipper applications are written
against the firmware API surface, not against hardware registers. Everything
interesting about them lives in that API contract.

Consequences:

- There is no hardware accuracy to preserve. Nobody can observe the exact
  physical RAM layout of a real device, so Narval chooses its own guest
  address map. What must be faithful is **observable behavior**: ABI layouts,
  enum values, callback signatures, event ordering, blocking semantics.
- Hardware-facing APIs (sub-GHz, NFC, infrared, GPIO) are modeled as "device
  present, nothing attached" rather than initialization failures — that is
  what applications on real hardware experience in the same situation, and
  most of them degrade gracefully when written that way.

## 2. Execution model

```text
┌────────────────────────────────────────────────────────┐
│  adapters: CLI (desktop) · Android app (JNI)           │
├────────────────────────────────────────────────────────┤
│  application facade: RuntimeHost                       │
├────────────────────────────────────────────────────────┤
│  runtime: RuntimeSession · scheduler · work queue      │
│     ├─ CpuEngine (Unicorn, ARM Cortex-M profile)       │
│     ├─ GuestMemory (paged, per-region permissions)     │
│     ├─ api dispatcher → thunks at 0x60000000           │
│     └─ services: furi · gui · storage · libc · ...     │
├────────────────────────────────────────────────────────┤
│  loader: ELF parsing · relocation plan · .fapmeta      │
└────────────────────────────────────────────────────────┘
```

The dependency rule is strict: domain types depend on nothing, services do
not know who drives them, adapters never reach inside the CPU or memory
layers. `RuntimeHost` is the single coordination point an adapter talks to.

### The pump loop

Execution is driven in bounded slices. One `pump_once` call:

1. Executes pending **guest work items** (callback invocations) first — they
   are the producers that can unblock everything else: input events, timer
   expirations, custom events.
2. Processes completed callback results (input consumption, navigation
   decisions).
3. Gives every live furi thread a bounded instruction slice, waking blocked
   threads whose waits can now be satisfied.
4. Resumes the main context where the application entry point runs.

Adapters differ only in how they drive this loop: the CLI pumps fixed
20k-instruction slices advancing virtual time by 10ms each; Android pumps
continuously on a native thread with wall-clock-paced virtual time.

## 3. Guest memory architecture

```text
0x00000000  null guard — unmapped, faults are diagnostic gold
0x10000000  loaded image: .text/.rodata/.data/.bss
0x20000000  guest heap (malloc family)
0x30000000  execution context stacks
0x60000000  imported API thunks (executable external-RAM window)
0x70000000  imported API variable backing objects
```

Two non-obvious constraints shaped this map:

- **ARM memory-map realities apply even in emulation.** The Cortex-M profile
  treats `0x40000000..0x5fffffff` as peripheral/XN space; an early layout that
  placed thunks there died with inexplicable CPU exceptions on first import
  call. Thunks live in the external-RAM window instead.
- **Unicorn memory is page-granular.** Regions needing different permissions
  must start on separate pages, even though the logical `GuestMemory`
  interface stays byte-exact.

Imported API **variables** (not just functions) are real objects in guest
memory at `0x70000000` — applications read them directly, so the backing
store must exist and be laid out exactly as the firmware defines.

## 4. ELF loading and relocation

A `.fap` is a 32-bit little-endian relocatable ARM ELF object, usually
`ET_REL`. Loading is section-header-driven — program headers are irrelevant.

Key facts established against the firmware's own loader:

- **Imports resolve by GNU-style name hash** (`h = h*33 + c` from `0x1505`)
  against the firmware API table — undefined symbols in the fap are resolved
  through this mechanism, and resolution must be *profile-aware* because API
  tables differ across firmware generations.
- The minimum relocation set: `R_ARM_ABS32`, `R_ARM_REL32`, `R_ARM_TARGET1`,
  `R_ARM_CALL`, `R_ARM_JUMP24` and the Thumb relocation family.
- **`.fast.rel.*` sections exist** — Flipper's compressed custom relocation
  format. Narval reads the canonical `.rel.*` tables; the fast variants are
  the same information compressed for the physical device's loading speed.
- `.fapmeta` (magic `0x52474448`) carries the manifest: API major/minor,
  hardware target, stack size, name, icon. Applications with `stack_size ==
  0` are plugins, not standalone apps.
- Entry is `int32_t entry(void*)` after init arrays run; fini arrays run at
  exit.

## 5. ABI boundary

Target ABI: ARM EABI little-endian, Thumb-2, Cortex-M4, **hard-float**
(`-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16`).

The rules that make or break compatibility:

- `CpuContext.pc` stores the canonical even address; bit0 of function
  pointers is part of the pointer value and is stripped only at the CPU
  execution boundary. Unicorn's M-class profile demands Thumb entry state —
  that is an adapter detail, not a runtime-wide contract.
- Variadic functions (`printf`, `snprintf`, `furi_log_print_format`) are a
  special zone. `%s`/`%p` must read from **guest** memory, never host memory;
  they can never be "just forwarded" to host libc.
- Out-parameters of libc functions (`strtol`'s endptr, scanf targets) must be
  written back into guest memory with addresses recomputed in guest space.
  Losing the endptr writeback silently stalls every parser loop in the guest
  until it dereferences garbage — this was a real bug class.
- Structs passed by value need an explicit per-case ABI rule; there is no
  general shortcut.

## 6. The continuation architecture

This is the heart of Narval and the hardest part to get right. The central
invariant: **no host thread per guest thread**. All guest concurrency is
green-threaded inside the runtime.

### Blocking as suspension

Any blocking API call — `furi_delay_ms`, `furi_message_queue_get` with a
timeout, mutex acquire, `view_dispatcher_run` — is a suspension point:

1. The full CPU context is captured.
2. A `WaitDescriptor` records what the guest is waiting for.
3. Execution unwinds out of the CPU engine.
4. Later, when the wait can be satisfied, the result value is written into
   the guest registers and execution resumes exactly at the return point.

The wait taxonomy is explicit: message queue readable/writable, mutex
acquirable, timer expiry, dispatcher exit, file browser completion — each
with its own satisfaction logic chained through the services.

### Nested callbacks — the deep end

Firmware applications constantly invoke host-triggered guest callbacks: draw
callbacks, input callbacks, timer callbacks, subscriber callbacks. Two hard
shapes had to be solved:

**Budget exhaustion mid-callback.** A long draw callback can exceed its
instruction budget. Solution: the suspended context travels inside the work
item itself, and the next pump resumes it exactly at the interruption point.
First-time setup (argument marshalling, payload copy) must be skipped on
resume — re-preparing a resumed callback corrupts state it already produced.

**Blocking inside a nested callback.** The genuinely hard case: a guest
callback itself calls a blocking API. The host API handler frame is
mid-call-stack when the guest sleeps. Solution: the wait descriptor travels
with the work item, resumption happens only after the satisfaction chain
completes, and — critically — **live stack windows are captured and
restored**. Sleeping callbacks' frames must survive other callbacks
executing on the shared callback stack in the meantime.

### Why virtual time matters

`furi_delay_ms` never sleeps the host. Virtual time advances in controlled
steps per pump; timers expire against virtual ticks. This makes behavior
deterministic and testable, and prevents games from burning host CPU in
genuine busy-wait patterns (which real Flipper games sometimes use — the
input service there is a separate thread, here nothing runs unless pumped).

## 7. Input: two independent pipelines

This is the most commonly misunderstood part of the firmware input model,
and getting it wrong manifests as "buttons do nothing at all":

1. **GUI routing** — the gui service dispatches key events to the focused
   viewport's input callback, or into the view dispatcher's widget handling
   for submenu/widget/popup/text-input views.
2. **The `input_events` pubsub** — games with their own event loop open the
   `input_events` record and `furi_pubsub_subscribe` with a callback. In the
   firmware, the input service publishes events to this pubsub and the GUI is
   merely one subscriber among potentially several.

Injection must publish to **both** pipelines unconditionally — consumption by
one never suppresses the other. Applications using the pubsub never call
`view_port_input_callback_set` at all; before the pubsub was implemented,
their every key press vanished silently.

The pubsub subscriber callback receives `(const void* message, void*
context)` with the message marshalled into the callback's own stack window —
the standard InputEvent layout: `u32 sequence @0, u8 key @4, u8 type @5`,
padded to 8 bytes, `-fshort-enums` packing throughout.

## 8. GUI services

The gui service is the largest firmware surface Narval implements:

- **Viewports** — the primitive unit: draw callback + input callback +
  enabled state + orientation. Firmware semantics require that attaching a
  viewport (`gui_add_view_port`) triggers an immediate redraw — for many
  direct-viewport apps this is the *only* path to their first frame. A
  second ordering subtlety: applications that attach before installing the
  draw callback hit a null-callback redraw; the correct firmware behavior is
  to redraw again when the callback lands on an enabled viewport.
- **View dispatcher** — the scene/state machine most applications live in.
  `view_dispatcher_run` blocks for the application's lifetime; wait
  satisfaction must therefore never depend on main-context state.
- **Host-side widgets** — submenu, widget, popup, variable item list, text
  input, dialog_ex, file browser. These are rendered and input-handled
  host-side; only their semantic callbacks cross into the guest.
- **Modal dialogs** — `dialog_file_browser_show` blocks without any
  dispatcher, so modal rendering and input routing exist as a separate path
  independent of dispatcher state.

### The argument-order law

Firmware callback signatures must be matched *exactly* — verified against
firmware source, never intuition. Two inversions were found in the wild:

- submenu item callback: firmware `(context, index)`, Narval had `(index, context)`
- dispatcher custom event: firmware `(context, event)`, Narval had `(event, context)`

Neither crashes at the call site. Instead the small integer index or event
id lands in r0 as a "pointer", and the crash happens deep inside guest code
as a memory-fault read at a tiny address — `0x4`, `0x8`, index-plus-member
-offset arithmetic. This single bug class was responsible for most of the
startup-crash cluster in the catalog sweep.

## 9. Framebuffer and icons

The canonical panel format is 128×64 1bpp in u8g2 page/column ordering:
byte `(page, column)` covers rows `page*8..page*8+7` at column `column`, bit
`y%8`. Every consumer — CLI PBM export, Android display — reads through the
same accessor so the orientation is consistent everywhere.

Compressed icons decode with heatshrink parameters **window 8, lookahead 4**
(confirmed against the firmware asset pipeline). The canonical decoder
semantics matter: backreferences index into the **zero-filled circular
window**, not into already-emitted output. A valid stream can therefore
*start* with a backreference — sparse bitmaps compress exactly this way. A
naive decoder produces empty output for the entire compressed-icon
population while passing trivial unit vectors, because unit tests rarely
exercise the zero-window case; visual validation is mandatory.

Icon payload format: compressed frames start `01 00 <le16 compressed_size>
<stream>`; uncompressed frames start `00 <raw bitmap>`.

## 10. Storage virtualization

`/ext` and `/int` are virtual namespaces backed by host-private storage with
strict path jail semantics — no `../`, no symlink escape, no absolute
breakout. Applications actively use this: `/ext/apps_data/<app>/` fills with
real save files during normal operation, and file-picker flows (the modal
browser) navigate the same tree.

`.fapassets` bundles unpack into a per-app assets area. Storage errors are
modeled at the Flipper semantic level rather than leaking host errno.

## 11. Android integration

### Threading

One native thread per running session drives the pump loop continuously,
pacing virtual time by wall clock. All JNI entry points serialize on the
session mutex; input injection is safe against the pump because pump slices
are bounded and short.

### Display

The framebuffer polls at ~30fps into Compose state. The shell around it is a
faithful drawing of the physical device — sculpted 2.5:1 body, recessed
bezel with amber backlight (`#FFB521` family), the single big orange rocker
disc with center OK, small back disc, LED window. Touch zones map onto the
rocker geometry with **multi-touch chord support** — right+ok simultaneously,
exactly like physical buttons. Every press emits a proper press/release
pair.

### Catalog

The official catalog API (`catalog.flipperzero.one`) is public JSON.
Applications are browsed with store-style detail pages — screenshots,
descriptions, changelogs — and builds download per sdk coordinates: each
catalog version carries its own `target`/`api` pair, and the correct payload
for the right coordinates is a **raw ELF fap**, not a bundle. Hardcoding one
API version misses most builds.

## 12. Compatibility engineering

Compatibility is measured, not vibes-based. The methodology:

- A corpus of ~1010 catalog faps; ~117 are runtime-classified loadable
  applications (the rest are hardware-dependent or non-app packages).
- Sweep harness runs each with scripted input, captures the framebuffer,
  classifies renders/blank/weak/crash by nonzero byte content.
- The regression invariant: `tests/data/tetris.fap` must print exactly
  `finished, total instructions=1520`; 46/46 unit tests green.

Current standing: **109 renders / 5 blank / 2 weak / 1 crash**, from a
starting point of 86 renders. Every gain came from finding a *systemic*
root cause — never from per-app hacks. The remaining tail is genuinely
per-app: one deep VFP-related crash, one compute-loop application, and
measurement artifacts where scripted back-presses legitimately exit games
before the capture point.

## 13. Diagnostic signatures

Hard-won patterns, in the hope that future debugging skips straight to the
answer:

| Symptom | Root cause family |
|---|---|
| Memory-fault read at tiny address (`0x4`, `0x8`) inside a guest callback | Callback argument order inversion; the small int index/event is being dereferenced as the context pointer |
| App exits after two slices having drawn nothing | Wait satisfaction ignoring `wait.reason` — false-positive completion; also distinguish "no answer" from "answer is 0" |
| Direct-viewport app never draws first frame | Missing initial redraw on `gui_add_view_port` attach, or redraw-before-callback ordering race |
| Parser-driven app crashes deep in embedded data | Lost endptr writeback in `strtol`/`strtoul` family |
| Compressed icons decode to empty | Heatshrink backreferences must index the zero-filled circular window, not emitted output |
| App renders fine but ignores all buttons | Check which input pipeline it uses: pubsub subscribers never install viewport input callbacks |
| CPU exception on first imported call with no obvious cause | Thunks placed in the peripheral/XN window `0x40000000..` — Cortex-M fetch is impossible there |
| Work item crashes only when several callbacks interleave | Live stack windows of sleeping callbacks overwritten by newer ones — capture/restore required |
| "Weak" rendering with glyphs missing | Bitmap font width must be measured, never hardcoded; icon decode may silently produce zeros |

The meta-lesson: in an HLE runtime, nothing is ever "close enough".
Observable behavior is a contract of exact bytes and exact ordering, and the
failures almost never happen where the mistake was made.
