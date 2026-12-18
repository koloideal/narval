![banner](assets/banner.png)

<p align="center">
<b>narval</b> — a Flipper Zero application runtime for Android.<br/>
Runs unmodified <code>.fap</code> binaries: real Cortex-M4 guest code, the firmware reimplemented beneath it.
</p>

<p align="center">
<a href="../../actions/workflows/ci.yml"><img src="https://github.com/koloideal/narval/actions/workflows/ci.yml/badge.svg" alt="ci"/></a>
<a href="../../releases/latest"><img src="https://img.shields.io/github/v/release/koloideal/narval?include_prereleases" alt="release"/></a>
<img src="https://img.shields.io/badge/core-C%2B%2B20-orange" alt="c++20"/>
<img src="https://img.shields.io/badge/license-MIT-green" alt="license"/>
</p>

<p align="center">
<img src="assets/gameplay_flipjump.gif" alt="flipjump running inside narval" width="640"/>
</p>

---

## What this is

Narval is not a hardware emulator and not a simulator. Nothing models the
STM32WB55, its radios or its buses — because Flipper applications are not
written against hardware, they are written against the firmware. So the
guest program's own Thumb-2 machine code executes for real under
[Unicorn](https://www.unicorn-engine.org/), and every call it makes into
the firmware — canvas, input, storage, timers, threads — lands in
host-side services that reproduce what the firmware would have done: exact
ABI layouts, exact callback conventions, exact blocking semantics.

The result is that the same binary that runs on the device runs here —
with no recompilation, no source access, and no per-app porting.

## What it does

- **Runs the real catalog.** ~875 of 1010 official-catalog applications
  come up alive in the behavioral scan — 850+ verifiably react to input.
  Not a claim: the corpus is re-scanned after every behavioral change,
  and regressions get mechanisms, not excuses.
- **The device is the interface.** The emulator screen is a rendered
  Flipper — sculpted shell, amber LCD backlight, the big orange rocker —
  with the framebuffer inside it and multi-touch chords on the controls.
- **The catalog is built in.** Browse the official Flipper app store with
  screenshots and descriptions, install with one tap, manage a library
  with icons extracted from `.fap` metadata.
- **More than a game console.** Bluetooth Low Energy paths turn the phone
  into a peripheral: the serial profile bridges guest byte streams to a
  real BLE service, and HID applications drive a dynamic GATT server whose
  report map is the byte-exact composite the firmware would advertise —
  keyboard, mouse and consumer control in one. NFC tag detections on the
  phone bridge into the guest scanner; the infrared transmit pipeline
  drives the IR blaster on phones that have one.
- **Plugins work.** `.fal` plugin loading is real — flipcraft's map chain
  and dndcharactersheet's modules load, resolve and render.
- **A headless CLI** for the desktop: run any fap with scripted input,
  capture the framebuffer, trace API calls — the same core the phone runs,
  reproducible byte for byte.

<p align="center">
<img src="assets/shot_tetris.png" alt="tetris" width="240"/>
&nbsp;
<img src="assets/shot_simon_says.png" alt="simon says" width="240"/>
&nbsp;
<img src="assets/shot_flipperpose.png" alt="flipper pose" width="240"/>
</p>

## What it does not do

Honesty is cheaper than issue reports.

- **No radio.** Sub-GHz receives silence because there is nothing to hear
  on a phone — which is also what a Flipper hears with no transmitter
  nearby. Applications written defensively degrade gracefully; the rest
  wait, frozen, exactly as they would on hardware.
- **No contact hardware.** UART, GPIO-cabled accessories, iButton/1-Wire
  have no truthful model on a phone and are not faked — applications
  blocked on them stay frozen. That is a correct answer, not a missing
  feature.
- **No card emulation.** NFC works in the reader direction; stock Android
  does not allow the card-emulation direction at the RF layer the firmware
  expects.
- **BLE hardware validation is young.** The HID and serial paths are
  byte-exact against the firmware's own descriptor tables and verified
  end-to-end through the in-process bridge; pairing against picky real
  hosts is the remaining mile, and it is on the v0.2.x roadmap.
- **Two documented crashes** remain in the corpus (0.2%), each with a
  mechanism write-up in `docs/compatibility.md` — including one popular
  game traded deliberately against a dev-demo plugin conflict.

## Installing

Grab `narval-0.2.0.apk` from the
[latest release](../../releases/latest), install, walk through the
onboarding, and either import `.fap` files or use the built-in catalog —
it downloads straight from the official Flipper application catalog.

## Building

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

Run a fap headless with scripted input and capture the framebuffer:

```console
NARVAL_INPUT_SCRIPT="3:ok,5:back" NARVAL_FB_OUT=frame.pbm \
    build/unicorn/narval run app.fap
```

## How it works, in one paragraph

Guest Thumb-2 code runs under a pinned Unicorn behind a replaceable
`CpuEngine` port. The runtime timeshares everything — entry point, worker
threads, timer, input and draw callbacks — onto a single pump thread as
cooperative green threads with exact capture/restore at every blocking
call, because that is what makes every interleaving reproducible.
Text is rendered by a behavior-faithful port of the firmware's u8g2
decoder with glyph bitmaps extracted byte-exact from the font sources,
because applications measure strings in pixels and text is an ABI, not a
rendering detail. The framebuffer is the real 128×64 1bpp panel. Input
follows the firmware's two independent pipelines. Storage is a jailed
virtual filesystem with firmware-exact aliasing. The full technical
handbook — architecture, execution model, memory, ABI, loader, GUI,
hardware bridges — is in [docs/](docs/README.md), written for people who
want to hack on the runtime.

## License and attribution

MIT for the runtime itself. Flipper firmware is GPL — no firmware blobs,
application binaries or copyrighted assets are committed or bundled; the
catalog is downloaded by the client at runtime. u8g2 font bitmaps are
extracted from BSD-licensed sources with provenance documented in
`docs/gui.md`. Narval is an independent project, not affiliated with
Flipper Devices Inc.

---

<p align="center"><i>powered by kolo 🦀</i></p>
