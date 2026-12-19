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
<img src="assets/gameplay_doom.gif" alt="doom running inside narval on a real phone" width="700"/>
<br/>
<i>DOOM, unmodified, on a phone — <a href="assets/gameplay_doom.mp4">full footage with sound</a></i>
</p>

---

## 🐬 What this is

Your Flipper apps, in your pocket, without the Flipper. Narval executes the
guest program's own Thumb-2 machine code for real under
[Unicorn](https://www.unicorn-engine.org/), and every call it makes into the
firmware — canvas, input, storage, timers, threads — lands in host-side
services that reproduce what the firmware would have done: exact ABI layouts,
exact callback conventions, exact blocking semantics.

No recompilation. No source access. No per-app porting. The same binary that
runs on the device runs here.

## ✨ What you get

- 🎮 **The catalog, for real.** 858 of 1010 official-catalog applications —
  85% — verifiably react to input in the behavioral scan, and not a single
  one crashes the runtime. This is measured, not claimed: the corpus is
  re-scanned after every behavioral change, and regressions get mechanisms,
  not excuses.
- 🕹️ **The device is the interface.** The emulator screen is a lovingly
  rendered Flipper — sculpted shell, amber LCD backlight, the big orange
  rocker — with the framebuffer inside it and multi-touch chords on the
  controls. It plays as good as it looks.
- 🛒 **The store is built in.** Browse the official Flipper app catalog with
  screenshots and descriptions, install with one tap, manage your library
  with icons extracted straight from `.fap` metadata.
- 🔵 **Your phone becomes a Bluetooth peripheral.** The serial profile
  bridges guest byte streams to a real BLE service, and HID applications
  drive a dynamic GATT server whose report map is the byte-exact composite
  the firmware would advertise — keyboard, mouse and consumer control in one.
- 💳 **NFC that actually does things.** Tag detections on the phone bridge
  into the guest scanner, and the emulated tags are first-class: ultralight
  writes, counters, tearing flags and lock semantics all behave like silicon.
- 📡 **Infrared out.** The transmit pipeline drives the IR blaster on phones
  that have one — universal-remotes just work.
- 🧩 **Plugins load.** `.fal` plugin support is real — flipcraft's map chain
  and dndcharactersheet's modules load, resolve and render.
- 🖥️ **A headless CLI** for the desktop: run any fap with scripted input,
  capture the framebuffer, trace API calls — the same core the phone runs,
  reproducible byte for byte. Your CI can play Flipper.

<p align="center">
<img src="assets/shot_installed.jpg" alt="library" width="250"/>
&nbsp;
<img src="assets/shot_catalog.jpg" alt="catalog" width="250"/>
&nbsp;
<img src="assets/shot_settings.jpg" alt="settings" width="250"/>
</p>

## 🧭 The honest edges

Physics still applies, briefly:

- **Sub-GHz and contact hardware** (UART, GPIO, iButton) have no truthful
  model on a phone, so radio silence is what applications hear — the same
  silence a Flipper hears with nothing transmitting nearby. Apps written
  defensively degrade gracefully; the rest wait patiently, exactly as they
  would on hardware.
- **NFC card emulation** is reader-direction only — stock Android doesn't
  expose the card-emulation RF layer the firmware expects.
- **BLE pairing against picky real hosts** is the remaining validation mile
  and it's being driven right now — the byte-level paths are already exact.

## 📦 Installing

Grab the apk from the [latest release](../../releases/latest), install, walk
through the onboarding, and either import `.fap` files or use the built-in
catalog — it downloads straight from the official Flipper application
catalog.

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

Run a fap headless with scripted input and capture the framebuffer:

```console
NARVAL_INPUT_SCRIPT="3:ok,5:back" NARVAL_FB_OUT=frame.pbm \
    build/unicorn/narval run app.fap
```

## ⚙️ How it works, in one paragraph

Guest Thumb-2 code runs under a pinned Unicorn behind a replaceable
`CpuEngine` port. The runtime timeshares everything — entry point, worker
threads, timer, input and draw callbacks — onto a single pump thread as
cooperative green threads with exact capture/restore at every blocking
call, because that is what makes every interleaving reproducible. Hot
host-side firmware calls dispatch in-hook without leaving the emulation
loop, which is why software renderers push millions of guest instructions
per second. Text is rendered by a behavior-faithful port of the firmware's
u8g2 decoder with glyph bitmaps extracted byte-exact from the font sources,
because applications measure strings in pixels and text is an ABI, not a
rendering detail. The framebuffer is the real 128×64 1bpp panel. Input
follows the firmware's two independent pipelines. Storage is a jailed
virtual filesystem with firmware-exact aliasing. The full technical
handbook — architecture, execution model, memory, ABI, loader, GUI,
hardware bridges — is in [docs/](docs/README.md), written for people who
want to hack on the runtime.

## 📄 License and attribution

MIT for the runtime itself. Flipper firmware is GPL — no firmware blobs,
application binaries or copyrighted assets are committed or bundled; the
catalog is downloaded by the client at runtime. u8g2 font bitmaps are
extracted from BSD-licensed sources with provenance documented in
`docs/gui.md`. Narval is an independent project, not affiliated with
Flipper Devices Inc.

---

<p align="center"><i>powered by kolo 🦀</i></p>
