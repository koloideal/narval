![banner](assets/banner.png)

**Narval** is a high-level-emulation runtime that executes unmodified Flipper Zero `.fap` applications on Android — real Cortex-M4/Thumb-2 guest code, firmware APIs reimplemented host-side, and a launcher that looks like the device itself.

![C++](https://img.shields.io/badge/core-C%2B%2B20-orange)
![Kotlin](https://img.shields.io/badge/android-Kotlin%20%2B%20Compose-blue)
[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

---

## ✨ Features

- **Runs unmodified `.fap` binaries** — no recompilation, no source needed. ELF loading with full relocation support, including Flipper's compressed `.fast.rel` sections
- **~875 of 1010 catalog applications run alive in the behavioral scan** — 850+ verifiably react to input; games, tools, clock faces, everything UI-oriented. Compatibility is measured behaviorally against a corpus of the entire official catalog, not asserted
- **Faithful firmware semantics**: cooperative green-thread scheduler, blocking API waits as suspension points, nested guest callbacks that can themselves block, heatshrink-compressed icon decoding, both input pipelines (viewport routing *and* the `input_events` pubsub)
- **Device-in-device Android shell**: the app renders the physical Flipper — sculpted shell, amber LCD backlight, the big orange rocker — with multi-touch chords on the controls
- **Official catalog built in**: browse the Flipper app store with screenshots and descriptions, install with one tap, library with icons extracted from `.fap` metadata
- **Headless CLI** for debugging and regression-testing faps on desktop, with framebuffer capture and scripted input

## 🧠 How it works, in one paragraph

Narval is not a hardware emulator: nothing models the STM32WB55, its radios or its buses. Guest Thumb-2 code executes under [Unicorn](https://www.unicorn-engine.org/) behind a `CpuEngine` interface, and when it calls into the firmware — drawing on the canvas, reading input, opening files — the call lands in host-side C++ services that reimplement what the Flipper firmware would do. The framebuffer is the real 128×64 1bpp u8g2 panel; input events follow the firmware's exact ABI layout; timers, mutexes and message queues are modeled as runtime objects rather than stubbed away. The full technical handbook — architecture, execution model, memory, ABI, loader, GUI, storage, hardware bridges, Android integration — lives in [docs/](docs/README.md).

## 📥 Installing

Grab `app-debug.apk` from the [latest release](../../releases) (or build it yourself below), install, and either import `.fap` files or use the built-in catalog — it downloads straight from the official Flipper application catalog.

## 🔨 Building

Runtime core and desktop CLI:

```console
cmake -B build/unicorn -S . -GNinja
cmake --build build/unicorn
ctest --test-dir build/unicorn
```

Android app:

```console
cd android && ./gradlew assembleDebug
```

Run a fap headless with scripted input:

```console
NARVAL_INPUT_SCRIPT="3:ok,5:back" NARVAL_FB_OUT=frame.pbm build/unicorn/narval run app.fap
```

---

<p align="center"><i>powered by kolo 🦀</i></p>
