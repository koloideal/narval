# The ABI boundary

Every firmware API call a Flipper application makes is a cross-world
transaction: guest Thumb-2 code on one side, host C++ on the other, and a
precise contract in between. This document is about that contract — how
arguments travel, why struct widths are a minefield, how firmware
structures come to exist in guest memory, and the discipline that keeps
thousands of these transactions per second honest.

## Contents

1. [The calling convention and the dispatch cycle](#1-the-calling-convention-and-the-dispatch-cycle)
2. [The first rule: verify against firmware, never intuition](#2-the-first-rule-verify-against-firmware-never-intuition)
3. [Structs by value](#3-structs-by-value)
4. [Variadic functions read guest memory](#4-variadic-functions-read-guest-memory)
5. [The width discipline: `-fshort-enums` is the law](#5-the-width-discipline--fshort-enums-is-the-law)
6. [Exact C layouts and the failure of packed intuition](#6-exact-c-layouts-and-the-failure-of-packed-intuition)
7. [Materialized firmware structures](#7-materialized-firmware-structures)
8. [Records: materialize, never fabricate](#8-records-materialize-never-fabricate)
9. [Callback signatures](#9-callback-signatures)
10. [The out-parameter size discipline](#10-the-out-parameter-size-discipline)
11. [Truthful negatives](#11-truthful-negatives)

---

## 1. The calling convention and the dispatch cycle

The target is ARM EABI little-endian, Thumb-2, Cortex-M4, hard-float —
the exact flags the firmware toolchain uses. Integer and pointer arguments
follow AAPCS without simplification: r0-r3 then the stack, floats in
s-registers. That last part bites in practice — float arguments arrive in
s0-s15, and stack indexing for overflow arguments counts only the
integer/pointer sequence, so a float in the signature shifts nothing in
the r-registers. `infrared_async_tx`'s duty cycle arriving in s0 is the
kind of detail that compiles either way and works in only one.

PC bookkeeping has one subtlety worth knowing: `CpuContext.pc` stores the
canonical even address, while bit0 of function pointers is part of the
pointer value everywhere else — it is stripped only at the CPU execution
boundary, because Unicorn M-class requires Thumb-bit-set entry. That is an
adapter detail; nothing outside the CPU engine should depend on it.

Every API call is the same cycle. The guest `bl` lands in the thunk window;
the code hook stops execution *before* the thunk bytes run; the session
maps the hit address to an import placement and its handler; the handler
reads arguments from the captured context, executes host logic, writes
results back; execution resumes at the return address. Imports are
functions **and variables** — data imports need backing objects in guest
memory, populated by type: registry tables, vtable structs of synthetic
no-op thunks, interface descriptors.

An unknown import never silently becomes a no-op. It either blocks the
load or is explicitly stubbed and reported — because a silent stub
returning zero where a handle is expected does not crash at the boundary;
it kills the application twenty calls later in a place that implicates
nothing.

## 2. The first rule: verify against firmware, never intuition

Argument order is verified against the firmware header before the handler
is written. This rule exists because of the class of bug it prevents, and
the class is worth understanding precisely: every marshalled argument is
a u32, so a wrong order **compiles perfectly and crashes nowhere near the
mistake**. The canonical incident: `furi_thread_alloc_ex(name, stack_size,
callback, context)` was once read as `(callback, stack, context)`. Every
worker thread in every application started execution at the address of
its own name string — ASCII bytes interpreted as Thumb code — and died
silently. Dozens of applications froze for what looked like unrelated
reasons. The fix was one line; the hunt was days.

The reference is the local firmware clone at `~/.cache/flipperzero-firmware`.
Use it before implementing, not after debugging. The same rule covers
guest callback signatures in the other direction — see §9.

## 3. Structs by value

Structs larger than a word that cross the boundary by value follow the
AAPCS hidden-out-pointer convention: the caller allocates space, passes a
pointer in r0 as the implicit first argument, declared parameters shift by
one, and r0 on return repeats the out-pointer. The implementation must
write the struct into guest memory at that pointer — packing fields into
registers is the seductive wrong answer, because r0-r3 looks like "four
words of struct" until you check the ABI.

`dolphin_stats` is the confirmed case: `DolphinStats` is 24 bytes, and
reading arg1 as the descriptor (forgetting the shift) would misalign every
field access downstream. Smaller by-value cases exist too — the NFC
scanner event travels 12 bytes across r0-r2 with context in r3 — and each
one is implemented only after its per-case rule is established. There is
no generic struct-by-value machinery, on purpose: the cases are few, and
each one wrong is a catastrophe.

## 4. Variadic functions read guest memory

`printf` and family are their own zone of responsibility, never forwarded
to host libc. The reason is obvious once stated and invisible until
debugged: `%s` and `%p` carry **guest** pointers, and dereferencing them
in host memory reads garbage or crashes the host. The guest printf
implementation (`core/src/services/kernel/guest_printf.cpp`) walks the
format, reads pointee data from guest memory at guest addresses, and
formats locally.

The same discipline applies to libc out-parameters: `strtoul`'s endptr
must be written into guest memory at the guest pointer. Embedded-data
parsers advance exactly by endptr — losing it means the next iteration
reads a null pointer, and the failure surface is a parser that silently
produces nothing.

## 5. The width discipline: `-fshort-enums` is the law

Firmware is compiled with `-fshort-enums`: an enum object occupies one
byte when its values fit, not four. bool is one byte. The consequence for
the boundary: access width is dictated by the type in the firmware header,
and the convenient u32 is wrong often enough to be a bug class.

The confirmed precedent is instructive because the failure is so indirect.
`furi_string_utf8_decode` once read `FuriStringUTF8State` as u32. The wide
read pulled bytes of the adjacent unicode value into the state — instantly
corrupting the state machine — and the wide writeback clobbered the
neighbor field. hangman keeps that state at an unaligned address one byte
below a 4-aligned u32, so the corruption pattern depended on frame layout:
exactly the kind of bug that vanishes when you instrument it. The sweep
that followed fixed the same class in four places: subghz decoder layout,
the serial handle `in_use` byte, the notification type byte, the utf8
state byte.

The width question also shapes event structures — the NFC scanner array
is the showcase, documented in `hardware-services.md` — and enum order
matters as much as width where applications index tables by protocol
number. When in doubt: open the firmware header, count the enum values,
size the access.

## 6. Exact C layouts and the failure of packed intuition

Structs materialize under the C ABI — with alignment padding — not under
whatever packed layout intuition suggests. firmware `DateTime` is the
canonical specimen: five one-byte fields, then a padding byte at +5, the
u16 year aligned at +6, weekday at +8 — ten bytes total. dcf77_clock_spoof
indexed `WEEKDAYS[(weekday-1)%7]`; a packed write (year at +5, weekday at
+7) read zero for weekday, producing `WEEKDAYS[-1]`, a garbage string
pointer, and a fault in printf — three removes from the actual mistake.

The complementary experiment also deserves recording because it
demonstrates the project's empiricism: filling heap and stack slack with
a 0xCD "dirty RAM" marker, on the theory that hardware memory is dirty,
produced 43 regressions and was reverted. Applications validly read zeroed
slack fields, and the marker byte lands in length and flags fields far
more often than it helps anything. The rule that survives: exact layout
from the header first, alignment included; dirty memory only with direct
evidence of need.

## 7. Materialized firmware structures

Many applications — especially ones ported from firmware-internal code —
are compiled against internal headers and read structures directly,
bypassing accessors entirely. For them, an opaque handle is a type error
with a segfault attached. The rule: if an import returns a pointer to a
firmware structure, or the guest dereferences a record, the structure
exists physically in guest memory with the exact firmware layout.

The gallery is extensive — `ViewDispatcher`, `ViewPort` (whose callback
offsets at +0x10/+0x14/+0x18/+0x1c applications read directly to chain
their own hooks), `View`, `Canvas` (documented with its framebuffer mirror
in `gui.md`), `NotificationApp`, `Bt`, `Power`, `FuriHalSerialHandle`,
`BleGlueC2Info`, `SubGhzDevice` with its vtable of synthetic thunks. The
dual consequence flows through the whole GUI layer: every dispatch handler
accepts both a handle and a struct pointer, resolving through the ptr-map,
because different applications pass different representations of the same
object.

A subtler variant: firmware-internal applications embed widget structs
inside their own app struct and pass raw guest pointers into widget APIs
instead of handles from `*_alloc`. Each widget type grows a resolve
function (`resolve_submenu_handle` et al.) that binds the live host object
to the guest address at first use. The discipline: write the resolve
function when adding the widget, not after the corpus crash demonstrates
the need.

Registry tables have their own trap. `FLIPPER_*` tables ship with a
`*_COUNT`, and applications iterate `i <= count - 1` — with count zero the
loop runs four billion iterations into unmapped memory. The correct empty
table is count one with a zeroed sentinel record, which terminates both
iteration styles.

## 8. Records: materialize, never fabricate

`furi_record_open` is the service-locator of the firmware world, and its
implementation is a gallery of per-name materialization — each shaped by
what real applications do with that record. `power` materializes `struct
Power` with a real pubsub and a PowerMessage-capable queue, because
settings applications do genuine request/response on it. `notification`
materializes `struct NotificationApp` with settings carrying firmware
defaults — brightness and volume at 1.0f, because doom reads
`speaker_volume` with a `vldr` and saves/restores levels around its sound
management; an additional plausible float sits at +0x34 because older
firmware laid the field lower and that is the observed read site.
`desktop` gets a generous block whose every pointer slot aims at a shared
zeroed filler — any pointer-field read lands in mapped memory.
`input_events` yields the same shared pubsub to every opener, because
that is what a broadcast channel is. `gui` materializes as well — a
late reversal after years of token-dom: plugin_demo dereferences the
record through a fork-sdk internal layout (`ldr [record, #0x48]`), which
a small-integer token cannot survive. The wrinkle that delayed the fix
for a whole round: the materialized gui record must ALSO be registered
in the handle table, because furious_birds freezes at its splash screen
iff `record_open("gui")` performs no registry insert. The control
experiments were exhaustive — magnitude, heap layout, backing content,
and handle numbering each isolated and ruled out — and the residual
mechanism is scheduling-order sensitivity amplified through host-side
container iteration order, not fully reversed. The insert is part of the
gui record contract; do not optimize it away.

The hard-won rule concerns unknown names. The original fallback — a
small-integer handle for anything unrecognized — was itself a crash
class: applications built against fork firmwares dereference records
through internal layouts, and a small integer in a pointer slot means the
first store writes to address 0x8. input_settings wrote its vibro byte
exactly there, through a record that exists only in the fork it was built
against. Now unknown names materialize as zeroed structs with filler
pointers in pointer slots, cached per name — preserving firmware identity
semantics (same record, same pointer) — and the application gets the
truthful negative: the record exists, the service behind it is inert.

### Service-api queues: the synchronous consumer pattern

Materializing the record struct is only half of the contract for services
whose client API is message-based. Firmware-internal applications — the
settings suite above all — do not call the exported service api for
everything; the private half of `bt_api.c`/`power` client code is compiled
into the fap itself, and it speaks to the service thread directly: post a
message struct into the service's queue, block on an api lock (an event
flag), wait for the service thread to consume the request and raise the
lock. Without a consumer the wait is forever — bt_settings built its
entire interface and then froze before the first frame on exactly this.

Narval's answer is the synchronous consumer, power first and bt following
the same shape. Queues created for service records carry a marker
(`power_api`, `bt_api`); `furi_message_queue_put` drains marked queues
immediately and processes the message host-side: the request payload is
parsed out of guest memory per the firmware struct layout, the operation
is performed or answered truthfully, out-parameters are written back, and
the lock's flag bits are raised — so the application's
`api_lock_wait_unlock_and_free` completes the moment it runs. The
invariant that must never break is the raise: an unanswered service-api
message is a permanent deadlock for this application class, because the
client side inside the fap has no timeout.

Two message ABI facts the implementation depends on, because the structs
differ per service: PowerMessage is `{ type u8 @0; union @4; lock @8 }`
while BtMessage is `{ lock @0; type @4; data @8; result @12;
profile_instance @16 }` — the lock sits at opposite ends, and both are
laid out under `-fshort-enums`. State answers reflect host truth rather
than fabrication: bt settings `enabled` is a sessional flag mirroring
that narval's bt subsystem is operational, exactly as firmware mirrors
its own service state within its lifetime.

One conflict in this space remains unresolved, and it is documented rather
than fixed because the fix requires information nobody has yet extracted.
plugin_demo dereferences the gui record as a struct and crashes on the
handle token; furious_birds freezes on its splash screen if the gui record
is a heap pointer instead of a small handle. Control experiments isolated
the *magnitude* of the returned value as the deciding factor — not heap
layout, not struct content — but the mechanism inside furious_birds is
unreversed. The resolution favors the popular application: builtin records
stay handles (no working application dereferences them), materialization
applies to unknown names. If plugin_demo ever matters, the path is
reversing the sensitivity or introducing per-app profiles.

## 9. Callback signatures

Callback argument order matches firmware exactly, verified against source
— and the failure mode for getting it wrong is the mirror image of the
outbound case. Inverting `(context, event)` into `(event, context)` does
not crash at the call site: the small integer — an event type, an index —
travels in r0 where the struct pointer belongs, and the crash happens deep
inside the guest callback at the first struct member read. The diagnostic
signature is a memory fault reading a tiny address: 0x4, 0x8, index plus
offset. Two inversions were found by exactly this signature — the submenu
item callback and the dispatcher custom event — and every new callback
type since gets an audit against the firmware headers before it ships.

Individual contracts worth knowing: `ButtonCallback(GuiButtonType,
InputType, void* context)` receives context in r2, not r0. And
`view_stack_input` pushes events down the stack top-first until consumed
— the stack itself has no pop-on-back logic, whatever intuition says a
back button should do.

## 10. The out-parameter size discipline

An out-parameter write must be exactly the size of the firmware struct —
not approximately, not generously. The reason is a guest-code idiom:
`push {r0-r6,lr}; add r0, sp, #N; blx api` places the scratch buffer *on
top of the saved-register area*. Writing longer than the struct clobbers
stacked registers, and the crash appears far from the corruption.
`furi_hal_rtc_get_datetime` once wrote 14 bytes into the 8-byte `DateTime`
scratch, destroying saved r4; the crash surfaced as "invalid view
dispatcher" on an innocent call, in a different subsystem, later.

The mirror-image rule governs the dispatch table itself: never bind a
handler with an out-parameter to a function name of a different signature
just to fill the table. `furi_hal_spi_release` was once bound to
`hal_usb_set_config`, which writes through arg1 — that is, through
whatever garbage the guest happened to have in r1. One `spi_release` call
landed on an r1 pointing into the caller's own frame and zeroed saved r4.
The corruption was invisible to write watchpoints because the write
happened inside a host handler — the watchpoint never saw guest execution
near it. Void functions bind `accept_noop` or `return_zero`, never a
foreign handler.

Two contracts from the USB/BT surface illustrate how deep the
verification goes. `furi_hal_usb_set_config(new_if, ctx)` — arg1 is ctx,
not an out-pointer, and firmware calls `new_if->init(...)` synchronously
before returning; narval reproduces this with invoke_sync, guarding on
`new_if[0]` pointing into the loaded image range because some applications
pass non-interface garbage. And the `usbd_*` symbols are data — vtable
structs whose slots are function pointers — so they resolve as variable
backing filled with no-op thunks; an application that writes a function
thunk address into `dev->driver` and jumps there lands in adjacent thunk
bytes (`udf` instructions), producing the distinctive `0xde01de` crash
signature that says "a function thunk was dereferenced as a struct".

## 11. Truthful negatives

The closing principle is the one everything else serves: fidelity is
measured by what applications survive and observe, not by what is
convenient to implement. Returning success for work that never happened
is the worst available option — worse than crashing — because it exports
the failure into the application's own data structures. Firmware error
enums use zero for success everywhere, so vigilance is the default state:
every `return_zero` is reviewed as a potential fabrication. Timeouts,
NotPresent, false are correct answers for absent hardware interactions.
Confirmations of failed operations never fire. And strictness that
hardware doesn't enforce — invalidated handles, checked frees — is its
own kind of fidelity bug when applications depend on the lenient
behavior, as the string tombstone model in `memory.md` shows from the
other side.
