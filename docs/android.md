# Android integration

The Android shell: how the same runtime core drives a phone, what the
JNI boundary looks like, how frames and input cross it efficiently, and
the lifecycle rules that were learned on real devices rather than from
documentation — each of them at the price of a debugging session. Read
before touching `android/`.

## Contents

1. [What the shell is](#1-what-the-shell-is)
2. [The JNI bridge](#2-the-jni-bridge)
3. [The runtime loop and frame delivery](#3-the-runtime-loop-and-frame-delivery)
4. [Lifecycle rules verified on device](#4-lifecycle-rules-verified-on-device)
5. [Exit gestures](#5-exit-gestures)
6. [The catalog client](#6-the-catalog-client)
7. [Permissions and degradation](#7-permissions-and-degradation)
8. [Diagnostics](#8-diagnostics)
9. [Build facts](#9-build-facts)
10. [Product design system](#10-product-design-system)

---

## 1. What the shell is

The application is a launcher-library plus an emulator shell. The library
holds installed faps with icons and one-tap launch, alongside the official
Flipper catalog with install-from-catalog. The emulator screen renders
the Flipper chassis whole — the device drawn on the phone, its physical
buttons as touch zones, the framebuffer living on the screen inside the
drawing. This is a deliberate design decision, not decoration: the shell
should feel like the device, not like a remote control for one.

Everything native goes through the same `RuntimeHost` the CLI uses. The
two adapters differ only in parameters — slice budgets, time pacing,
input sources — never in parallel implementations of runtime behavior.
That is what keeps desktop and phone behavior identical enough that a bug
reproduced in the CLI is a bug fixed on the phone.

## 2. The JNI bridge

`narval_jni.cpp` exposes the lifecycle surface (create/load/start/stop/
destroy), control (`nativeSetPaused`, input injection), frame access
(`nativeFrameIntoDirect` copies the published frame into a direct
ByteBuffer the Compose surface reads), status (`nativeIsFinished`,
`nativeRuntimeError`), and the hardware bridge registration points for
NFC and BLE.

Two decisions shape the bridge. First, the live runtime is held in a
**process-level singleton** rather than in Compose state: `remember` does
not survive activity recreation, and an orphaned native pump thread has
no one left to stop it — the singleton survives configuration changes and
is explicitly owned. Second, termination detection is defensive:
`host->finished()` only ever reports a *clean* guest exit, while a fatal
CPU error kills the pump thread without fanfare. The JNI layer therefore
treats a dead pump thread as termination — otherwise a crashed guest
would present as a frozen emulator screen forever, indistinguishable from
a legitimately idle application.

## 3. The runtime loop and frame delivery

The pump thread loops `pump_once(16000)`. The two numbers that matter and
why: the 16k budget — raised from 4k — costs at most ~180 µs of input
latency at pure-emulation speed, which is imperceptible, while quadrupling
per-pump throughput; and the sleep is **adaptive** — one millisecond only
when the pump reports no work done. The pre-fix unconditional sleep is
worth understanding as a cautionary tale: it capped throughput at roughly
a thousand pump iterations per second times four thousand instructions —
a 4M insn/s ceiling for anything compute-bound, meaning single-digit
frame rates for software renderers regardless of how fast emulation
itself ran. This, not emulation speed, was the true flipcraft bottleneck,
and it was invisible in every profile that measured the emulator rather
than the loop around it.

Frame delivery into the UI is a `try_lock` handoff — the consumer never
blocks the pump — which creates the dual obligation: the pump yields
(`std::this_thread::yield`) when it has been doing work, because a pump
that monopolizes the mutex starves the UI of frames even while the guest
races ahead. The published-frame mechanism — snapshot comparison as a
1 KB memcmp — means "is there a new frame" costs nothing when there is
not. Pause freezes the pump entirely rather than pausing inputs: virtual
time must not chase wall-clock time in a burst on resume, or every timer
the application has fires simultaneously on return.

## 4. Lifecycle rules verified on device

Each of these was learned on a real phone (SM-S9420), and most of them
are invisible in emulators and undocumented upstream.

The NFC permission must be declared in the manifest even though it is an
install-time permission. `enableReaderMode` registers a service callback
that the framework re-arms inside `NfcActivityManager.onActivityResumed` —
without the permission, the process dies with a SecurityException on
*every* resume after first visiting the emulator. The crash is inside
framework code; no try/catch in application code can intercept it. Only
the manifest prevents it.

Settings show only hardware the phone physically has — the NFC row is
gated on `FEATURE_NFC`, the IR row on `hasIrEmitter()`. Dead toggles are
not shown at all: sub-GHz has no radio on phones, and a toggle that
controls nothing is a lie in UI form.

Catalog offline behavior treats absence of data differently from empty
data. A network error returns null and never overwrites the cache —
because an empty list is not a valid catalog answer, and treating it as
one erases the user's offline library. Categories are cached on disk next
to the listing, and the UI retries fetching them with a bounded retry
loop rather than a one-shot effect — a one-shot at offline start once
left raw hex category ids on screen forever.

For adb-driven verification: Samsung's airplane-mode broadcast does not
actually disable radios — `svc data disable` plus `svc wifi disable` does.
Input injection for tests works in device pixels; the chassis back button
in landscape sits around (1985, 574), and a long-press is
`input swipe x y x y 1500`.

## 5. Exit gestures

Two ways out, both modeled on how the device itself behaves. Long-press
back — 1.2 seconds — is the unconditional force-exit to the library, but
the firmware navigation chain gets its chance first: an unconsumed back
event still travels to the application's own navigation callback, and
only when nothing consumes it does the exit happen. The chord left+back
held 700 ms is the fast alternative, clocked from the later of the two
presses so accidental near-simultaneous presses do not trigger it.

## 6. The catalog client

The official Flipper application catalog is a json API
(`catalog.flipperzero.one/api/v0/0`) whose builds exist only for specific
sdk target/api coordinate pairs — the payload is a raw fap ELF, and wrong
coordinates return a json error instead of a binary. Narval targets the
current stable firmware api line; the runtime itself cares about imports,
not labels, so the coordinate choice matters for download success rather
than execution.

The licensing posture is deliberate and mirrors the community catalog's
own: catalog applications are GPL binaries, so they are neither committed
to the repository nor bundled in the APK — the client downloads them at
runtime and caches locally. The same applies to the official resources
bundle.

The listing is paginated to exhaustion — the api answers a short or empty
page at the end — because the catalog is the whole point of the store
screen. An earlier revision capped the walk at 200 entries out of ~576,
and the store silently showed only the most recently updated third; the
cap read as a safety and behaved as a lie. What stays bounded is the
detail prefetch horizon (first 60 rows in display order): detail payloads
carry every screenshot, and warming the full catalog would burn hundreds
of megabytes of metered traffic on rows nobody scrolls to. Cold entries
cost one roundtrip on first tap through the lazy path.

## 7. Permissions and degradation

On the current feature set everything except BLE is install-time normal
permissions — NFC, vibration, internet, network state — and the IR
blaster is open. The single runtime permission flow is Bluetooth on API
31+, living in the emulator screen where it is needed. On denial the
bridge goes inert and logs the truth; the application keeps running
without BLE rather than crashing.

That pattern generalizes into a security rule for the whole shell: every
hardware bridge — NfcReader, IrBlaster, EffectPlayer, BlePeripheral —
must degrade without crashing, with try/catch around every system call.
Appops revocation and vendor quirks are unpredictable; a phone that
denies what its specs promise is a normal phone, not an edge case.

## 8. Diagnostics

`NarvalLog` is the shell's single logging point: every line goes to
logcat under tag `narval` and simultaneously to a file in app-private
storage — a ring buffer trimmed from 512 KB down to 384 KB, written on a
daemon thread because logging must never stall the render loop. The file
exports through the standard share sheet from settings. The tag taxonomy
(app/run/catalog/nfc/ir/settings/device) exists so that `adb logcat -s
narval` plus a tag filter is a complete debugging environment for the
shell layer, complementing the native diagnostics documented in
`development.md`.

## 9. Build facts

The Android build uses the gradle wrapper — `./gradlew` in `android/`,
which is also what CI runs (`./gradlew assembleDebug`). A system gradle
installation works too, but the wrapper pins the version and is the
reference. (Worth knowing historically: the wrapper only arrived with the
CI pipeline — earlier notes claiming "no wrapper in the repo" are stale.)

One build-system trap survives: core C++ sources are picked up through
`file(GLOB_RECURSE)`, which CMake caches at configure time. Adding a .cpp
in core therefore requires touching
`android/app/src/main/cpp/CMakeLists.txt` — otherwise the build succeeds,
the linker silently lacks the new translation unit, and the symptoms
appear far from the cause.

## 10. Product design system

The visual decisions are fixed and intentional. The brand language follows
the Flipper brandbook in spirit — pixel contrast, engineering precision,
orange-black-white energy, the feel of a tool rather than a toy — without
copying protected assets: no Flipper logo, no dolphin mascot, Narval has
its own mark. The 128×64 screen scales without smoothing; crisp pixels
are the correct rendering of the device's aesthetic, and blurring them
for polish would be neither faithful nor beautiful. The main flow stays
minimal — launch, framebuffer, controls — with diagnostics and
compatibility detail available but unintrusive. Errors translate into
user-comprehensible categories (missing symbols, unsupported relocation,
hardware-dependent feature) with technical depth behind expandable
details, because the user of a game launcher should not need to know what
an ELF is.
