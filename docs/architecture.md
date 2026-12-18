# Architecture

What Narval is, why it is shaped the way it is, and where every
responsibility lives. This is the map of the system — the other documents
in `docs/` are the territory, and most of them assume you have read this
one.

## Contents

1. [The HLE model](#1-the-hle-model)
2. [Technology stack and its reasoning](#2-technology-stack-and-its-reasoning)
3. [Layers and the dependency law](#3-layers-and-the-dependency-law)
4. [Ports: the seams that matter](#4-ports-the-seams-that-matter)
5. [The source tree](#5-the-source-tree)
6. [The services decomposition](#6-the-services-decomposition)
7. [Composition root](#7-composition-root)
8. [What is deliberately not built](#8-what-is-deliberately-not-built)

---

## 1. The HLE model

Narval is a high-level-emulation application runtime, in the tradition of
Wine rather than of machine emulators. The guest program's own machine
code — real Cortex-M4 Thumb-2, every branch and register allocation the
linker produced — executes for real. Everything that code *calls into* is
reimplemented at a high level on the host:

```text
FAP guest code
  -> CPU execution engine (Unicorn)
  -> imported firmware API thunk
  -> Narval API boundary
  -> host-side firmware services
```

The alternative — emulating the STM32WB55 down to its interrupts, DMA,
SPI buses and radio core, then booting the actual Flipper firmware on top
— was evaluated and rejected, and the reasoning is worth internalizing
because it shapes everything else. Flipper applications are not written
against hardware; they are written against the firmware API surface. The
interesting complexity of the target lives entirely in that API contract —
the struct layouts, the callback conventions, the event ordering, the
blocking semantics. Cycle-faithful silicon emulation would cost an order
of magnitude more engineering and purchase nothing an application can
observe.

The consequences form the project's epistemology. There is no hardware
accuracy to preserve, because nobody can observe the physical RAM layout
of a real device — so Narval chooses its own guest address map freely.
What must be faithful is *observable behavior*: ABI layouts, enum values,
callback signatures, blocking semantics, error codes, and — subtler than
any of these — the timing and leniency characteristics applications
implicitly depend on. Hardware-facing APIs model "device present, nothing
attached" rather than failure, because that is what hardware actually
presents. And correctness is measured externally: how much of the real
application corpus behaves indistinguishably from hardware. Internal
elegance is a means; corpus behavior is the scoreboard, and it is why API
development is corpus-driven — implement what real applications import,
in frequency order, never "implement everything".

## 2. Technology stack and its reasoning

The core is C++20, driven by CMake, tested with GoogleTest. The CPU engine
is Unicorn 2.1.4 — pinned, ARM-backend-only — sitting strictly behind the
`CpuEngine` interface. Android UI is Kotlin with Jetpack Compose. Python
exists only for corpus tooling, never in the runtime path.

Two decisions deserve their reasoning recorded. Rust is absent from the
core deliberately: it would add an FFI layer across Unicorn, JNI and the
font pipeline for no first-order benefit, and if a custom Thumb-2
interpreter is ever written, the engine interface is where that experiment
lives. And Unicorn itself is a spike-grade dependency, not an identity:
every interaction with it passes through one adapter file, the build can
drop it (`NARVAL_WITH_UNICORN=OFF`) for pure loader work, and the
replaceability is also license hygiene — Unicorn carries QEMU's GPLv2
lineage, so the adapter staying swappable is what keeps future
distribution questions open.

The text engine is a behavior-faithful port of the firmware u8g2 decoder
with font bitmaps extracted byte-exact from firmware sources — the
reasoning for that level of fidelity is a document of its own (`gui.md`),
because text turned out to be an ABI, not a rendering detail.

## 3. Layers and the dependency law

```text
Adapters            cli/ — headless CLI, scripted input, PBM dumps
                    android/ — Compose UI, JNI bridge, hardware bridges
       |
       v
Application facade  core/application/ — RuntimeHost: load/start/stop/
                    input/pump use cases, image loader, press model
       |
       v
Runtime             core/runtime/ — session, work queue, scheduler,
                    continuations
       |
       +--> core/cpu/       CpuEngine interface, Unicorn adapter
       +--> core/memory/    guest address space, heap, handles, strings
       +--> core/api/       ABI boundary, dispatcher, resolver, catalog
       +--> core/services/  firmware service implementations
       |
       v
Domain              core/domain/ — manifests, symbols, errors, value types
       ^
       |
Loader              core/loader/ — ELF, sections, relocations, assets
```

The dependency law is what keeps this diagram honest rather than
decorative. Domain types depend on nothing. Nothing below the facade knows
CLI or Android exist — no adapter header is ever included beneath
`core/application`. The runtime knows port *interfaces* but not concrete
Unicorn, Android, or host filesystem types. Adapters depend only on the
facade and its DTOs; they never reach into CPU or memory internals, which
is what makes the CLI and Android behaviorally identical by construction.

There is deliberately no god object. `RuntimeHost` is a small facade that
coordinates use cases; it does not parse ELF, execute instructions, or
implement GUI behavior — those live in their own modules behind narrow
interfaces. The test of the rule: you can read any module's header and
understand its complete contract without reading another module.

## 4. Ports: the seams that matter

The interfaces below are load-bearing architecture, not convenience
abstractions. They are what make the engine replaceable, the hardware
bridges optional, and the runtime testable without a phone. Bypassing one
is an architectural decision that belongs in the commit message.

| Port | Responsibility |
|---|---|
| `CpuEngine` | bounded-slice guest execution, context capture/restore, hooks, MMIO windows |
| `GuestMemory` | map/unmap/protect/read/write guest memory, the region model |
| `ApiResolver` | import resolution by GNU hash, profile-aware (strict/compatibility/lenient) |
| `ApiInvoker` | the ABI boundary itself — argument marshalling in both directions |
| `Clock` | virtual time, tick conversion, timer expiry |
| `InputSink` / `FramebufferSink` / `LogSink` | adapter-facing channels for keys, frames, logs |
| `VirtualStorageBackend` | backing storage for `/ext` and `/int` |
| hardware bridge interfaces | NFC/BT/IR — Android implementations on device, mocks in tests, null on desktop |

## 5. The source tree

```text
core/src/
  domain/       compatibility types
  loader/       elf_file, fap_package, fap_assets, memory_layout,
                relocation_plan/applier, section_loader
  memory/       segmented_guest_memory, guest_heap, guest_string, handle_table
  cpu/          cpu_engine glue, unicorn_cpu_engine — the only Unicorn consumer
  api/          api_catalog, api_dispatcher, api_import_layout/resolver,
                api_invocation
  runtime/      runtime_session, guest_work_queue, scheduler
  application/  runtime_host (facade + pump), runtime_catalog,
                fap_image_loader, fap_inspector, input_press_model,
                host_sync_invoker.h
  services/     firmware services — next section
  storage/      virtual_filesystem — the VFS itself
cli/            desktop CLI        android/   Gradle project
tests/          24 GoogleTest files, 158 cases
tools/          Python corpus and asset tooling
docs/           this documentation tree
```

## 6. The services decomposition

`core/src/services/` mirrors the firmware's own domain structure, in four
domains plus a framework root, with dependency direction forming a clean
DAG — `kernel` is a leaf, and nothing references upward:

- **kernel/** — the furi operating system surface: strings, sync
  primitives, threads, timers, pubsub, hal, paths, plus the libc family
  and guest printf;
- **gui/** — rendering and toolkit: the service orchestration and
  compositor, canvas, elements, the view pipeline, u8g2, and widgets split
  by type (dialog, popup, submenu, text_input, file_browser, button_menu,
  number_input, byte_input, variable_item_list);
- **system/** — storage (file ops, streams, flipper_format), notification,
  plugins, firmware assets;
- **hardware/** — nfc (split into scanner, poller core, iso3a/iso4a,
  ultralight, mifare classic, crypto1, listener, device data), bt,
  infrared, subghz, lfrfid, the MMIO peripheral service, input hardware.

The large service translation units were split mechanically along
column-zero function boundaries — same class, same behavior, function-set
parity verified before and after each split. The splits exist for
navigability, both human and tooling; they are not new abstraction
boundaries. The largest remaining file, `gui_service.cpp` at ~1800 lines,
is coherent orchestration — pump, compositor, dispatch routing — and stays
whole because splitting orchestration mid-flow harms readability rather
than helping it.

## 7. Composition root

`RuntimeHost` is the single assembly point: it constructs engine, memory,
services, session and catalog, and wires the closures between them — the
canonical example being the variable populator that lets the plugin
service materialize GUI backing objects without owning a heap. Both
adapters use it; neither does manual wiring of its own. This is what makes
policy differences between CLI and Android *parameters* — budgets, time
pacing — instead of parallel implementations that would drift.

One truthfulness requirement lives here and nowhere else: the runtime
catalog is built by `build_runtime_catalog()` from the same symbol harvest
that static inspection uses. If the runtime's view of implemented-vs-missing
ever diverged from what `narval info` reports, lenient-mode fallbacks would
mask real gaps — including inside plugin preload validation, where the
difference between loadable and not is the entire decision. When an
application newly fails at load after changes in this area, consider that
the report may have become newly *honest* rather than newly broken.

## 8. What is deliberately not built

Documented non-goals, so they are not rediscovered as missing work:

- **full silicon emulation** — rejected by the HLE model itself;
- **`furi_hal_uart`** — neither bridge nor stub backend, because no
  truthful model exists on Android and ten UART-cluster applications would
  freeze in a different place rather than come alive; their frozen state
  is correct (full reasoning in `hardware-services.md`);
- **iButton/1-Wire** — contact hardware with no truthful Android model;
- **NFC card emulation mode** — unreachable on stock Android;
- **`FlipperBridge`** — proxying to a real Flipper is not built, but the
  hardware seams are shaped so it remains possible;
- **host thread per guest thread** — forbidden as a base model. Green
  threads are the architecture, and `execution-model.md` explains both
  the mechanism and why it is not negotiable.
