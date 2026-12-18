# Guest memory

The guest address space: what the memory model guarantees, how the heap
behaves and *why* (every policy here is measured, not defaulted), how
handles and materialized objects cross the boundary, and the tombstone
semantics that make sloppy-but-hardware-survivable application behavior
work. Read before touching `core/memory`, the heap, or any struct
materialization.

## Contents

1. [The contract](#1-the-contract)
2. [The memory map](#2-the-memory-map)
3. [Page granularity is the truth](#3-page-granularity-is-the-truth)
4. [The heap zero-fill policy](#4-the-heap-zero-fill-policy)
5. [Free policy: tolerance where hardware tolerates](#5-free-policy-tolerance-where-hardware-tolerates)
6. [Handles and the tombstone test](#6-handles-and-the-tombstone-test)
7. [furi_string tombstones](#7-furi_string-tombstones)
8. [Permissions and self-patching](#8-permissions-and-self-patching)

---

## 1. The contract

The memory model rests on a small number of guarantees, each of which
exists because violating it once produced a bug class. Everything in
guest space is 32-bit little-endian, and the type system keeps it that
way: `GuestPtr` is a distinct type, so a guest address can never silently
flow into host pointer arithmetic or back. Host pointers never appear in
guest memory at all — the guest address space contains no real host
addresses, which is what makes every value in it interpretable at a
glance: small monotonic integers are handles (opaque host objects,
type-tagged, issued by `HandleTable`), large ones are guest memory.
Structs the guest reads directly are not simulated or proxied — they
physically exist in guest memory with exact ARM32 layout, packing,
alignment and endianness, a pattern important enough to have its own
document (`abi.md`). And the null page is never mapped: a null
dereference faults immediately, because null-deref faults are diagnostic
gold — they catch inverted callbacks, missing materialization and
half-initialized structs at the moment of the mistake rather than twenty
frames later. Out-of-bounds access is likewise a structured error, never
silent corruption.

One thing the model explicitly does not do: reproduce Flipper's physical
RAM map. Nothing observable depends on physical addresses, so fidelity
concentrates where it is observable — ABI and layout — and the address
plan is free to serve the implementation.

## 2. The memory map

```text
0x00000000  null guard — not mapped
0x10000000  loaded sections (.text/.rodata/.data/.bss) — main image
0x11000000  plugin image windows, +16 MB per plugin (n * 0x01000000)
0x20000000  guest heap
0x30000000  guest stacks / execution contexts
0x60000000  imported API thunks/trampolines (executable external-RAM window)
0x60800000  plugin thunk windows, +1 MB per plugin (n * 0x00100000)
0x70000000  imported API variables / backing structs
0x70800000  plugin variable windows, +1 MB per plugin
0x7f000000  manifest materialization window for plugins
```

The map may only change centrally in the memory layout module
(`core/src/loader/memory_layout.cpp` plus the loader defaults in
`fap_image_loader.h`). The range `0x40000000..0x5fffffff` must never hold
executable thunks under Cortex-M/Unicorn: it is the peripheral/XN window of
the ARM memory map and instruction fetch there raises a CPU exception.

The thunk window watch in the CPU engine covers the whole
`0x60000000 + 256 MB` neighborhood: the fetch hook does not know (and does
not need to know) how many plugin windows are actually mapped, guest code
never executes there outside thunks, and the cost is zero.

## 3. Page granularity is the truth

Unicorn-backed memory is page-granular. Two consequences, both verified by
corpus incidents:

- executable and data regions needing different permissions must be
  allocated at page-separated starts;
- access checks (`read`/`write`/`is_mapped`) follow **page-aligned region
  boundaries** (`aligned_base`/`aligned_size`), not byte-exact section
  sizes. Unicorn really did map the whole page, and guest code validly
  reads slack past the end of a section — on hardware the whole fap image
  lives in one contiguous RAM block with slack to the page end. Proof:
  pet_your_dolphin's `_I_*_mask` bitmap physically starts inside `.rodata`
  and runs past its byte size into the page tail. Byte-exact bounds checking
  would fault a read that hardware serves fine.

## 4. The heap zero-fill policy

`malloc` returns zeroed memory. This is a **measured decision**, twice
refined, not a default:

**Experiment 1 (2025-12-16) — uniform garbage fill.** Filling the heap with
a uniform 0xAA pattern for hardware fidelity (hardware heap is recycled
SRAM) gave 5 improvements against 26 regressions corpus-wide (crashes
4 → 19). Uninitialized pointer fields become wild pointers: hangman crashes
on `free(0xAAAAAAAA)`. The lesson is that real hardware garbage is *not* a
uniform pattern: pointer slots in recycled SRAM are practically always
zeros or valid stale pointers, which is exactly why sloppy applications
survive there. The true garbage distribution is unknown without hardware
measurements, and zero fill is empirically closer to hardware than any
uniform fill.

**Experiment 2 (2025-12-18) — recycled blocks.** The zeroing originally
happened only accidentally — unicorn maps fresh pages as zeros — while the
free-list recycler handed back dirty bytes. blackjack wrote the string
`"Blackjack config file"` into the heap, freed the block, and a subsequent
`malloc(0x14)` for an animation queue node picked up ASCII garbage in the
callback slot: the application reads the uninitialized node+8 and jumps to
it as a function (`pc = 0x6f63206b` = `"k co"` — the canonical ASCII-pc
crash signature). On hardware the same UB survives because stale slots are
zeros or valid pointers. Zeroing at `allocate()` time — every allocation,
fresh or recycled — completes the invariant rather than softening it.

**Known price, accepted and recorded**: gameoflife keys its field seed on
an uninitialized byte and stays empty on a zeroed heap. That is the cost of
the policy until real garbage-distribution data exists. Do not "fix" it by
re-introducing garbage.

## 5. Free policy: tolerance where hardware tolerates

The firmware memmgr does not validate frees. Applications on hardware
routinely survive sloppy frees because vPortFree corrupts silently and the
app typically exits before corruption matters. Crashing the whole guest on
a sloppy free is worse fidelity than a leak. The tolerated cases, all
no-ops:

- **interior pointer into any block** — scan covers free blocks too,
  because coalescing absorbs a freed block's start into its neighbor, so a
  double-free would otherwise resurface as "unknown pointer" after merge;
- **exact-start of an already-freed block (double-free)** — since
  `find_allocation` matches only live blocks, an exact-start hit in the
  scan is always a free block, the canonical double-free shape;
- **values in the range of ever-issued handles** — see next section.

A free of a genuinely unknown pointer still produces a structured error —
that is a corruption signal worth surfacing.

## 6. Handles and the tombstone test

Module objects in firmware (submenu, widget, …) are heap structures; in
narval they are small integer handles. The easy_flipper pattern legitimately
passes these small integers into libc `free` — because on firmware they
*are* heap pointers. For this to be survivable, a removed handle must stay
recognizable forever: `HandleTable::was_issued` is a tombstone test through
the monotonic cursor (`next_` never decreases, never reuses). Handles are
monotonic, so the tombstone is exact — no collisions, ever.

The same monotonicity is what makes the furi_string tombstone model safe
(next section).

## 7. furi_string tombstones

Firmware `furi_string_free` releases the string's heap memory, but the
struct and its content physically survive until overwritten. Producer–consumer
applications (sigdiary is the corpus proof) pass strings between threads and
read them after the producer already freed them; on hardware the race is
practically always won in the reader's favor.

Narval originally invalidated the handle strictly — more correct in the
abstract, but less truthful: reading the use-after-free pattern killed the
guest with "invalid furi string handle" for behavior hardware survives.
Current model:

- `free` sets a `freed` tombstone flag on the object; the object stays
  readable;
- reads fall through to the same guest memory, which recycles naturally —
  stale content or garbage, exactly the hardware semantics;
- double-free is a tolerated no-op per the free policy;
- handle monotonicity means a tombstoned handle can never collide with a
  new object.

This is a general principle, not a string special case: **strictness that
hardware doesn't enforce is a fidelity bug** when applications depend on
the lenient behavior.

## 8. Permissions and self-patching

`.text` gets Read|Execute; all non-exec loadable sections get Read|Write.
Notably `.rodata` is writable: on hardware the entire fap image lives in
RAM and the loader does not apply MPU protection, and real applications
validly self-patch descriptor tables in formally-readonly sections
(fmf2usb_midi, midiocarina). `.bss` is always zeroed. Read-only fidelity
here would be a fantasy of cleanliness that costs real compatibility.
