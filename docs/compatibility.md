# Compatibility: measurement, methodology, corpus state

How compatibility is defined, measured, and verified — the discipline that
drives all development priorities, plus the current corpus state and the
documented known-bad cases. Read before making any claim about what "works",
before regression-hunting, and before changing scanner configuration.

## Contents

1. [Compatibility policy](#1-compatibility-policy)
2. [Measurement discipline](#2-measurement-discipline)
3. [The behavioral scanner](#3-the-behavioral-scanner)
4. [Regression verification methodology](#4-regression-verification-methodology)
5. [Current corpus state](#5-current-corpus-state)
6. [Documented crashes](#6-documented-crashes)
7. [Classified non-crash states](#7-classified-non-crash-states)
8. [The blank-cluster triage](#8-the-blank-cluster-triage)

---

## 1. Compatibility policy

Compatibility is determined by symbols and behavior, never by
`major.minor` alone. Levels:

```text
Compatible           — all imports implemented and covered by behavioral tests
Loadable             — all imports resolve, semantics not fully confirmed
PartiallyCompatible  — some imports stubbed/missing, experimental run possible
Incompatible         — critical imports missing or ABI/format unsupported
```

The CLI reports per-file: manifest API/version/target/stack, required
imports, implemented/stubbed/missing breakdown, unsupported
relocations/sections, profile warnings — `narval info <fap> --json`.

Resolver modes: `strict` (official-style major gate + missing = failure),
`compatibility` (default: version is a warning, imports decide), `lenient`
(experimental, explicit stubs, detailed report).

## 2. Measurement discipline

The principles that keep every compatibility claim honest:

1. **Import-level scanning is necessary but not sufficient**: loadable ≠
   runs. `tools/corpus_compat.py` is the static histogram; the behavioral
   scan (run + framebuffer ink + input reactions) is the truth.
2. **Lenient-mode masking**: stubbed missing imports return 0 where a
   handle is expected and kill the application later and deeper. First
   diagnostic step for any misbehaving app: `narval info <fap> --json`,
   read `missing_symbols`.
3. **Scan deltas are valid only within identical scanner configuration**
   (input type, slice budgets, reaction windows). Transitions
   interactive→frozen between scans of *different* configurations are
   proven noise, not regressions — before any "regression" verdict,
   verify on the pre-change binary with the identical scan configuration.
4. **Regression claims require the control binary.** When scan_diff
   shows a delta, reproduce manually on both binaries; a delta that
   reproduces on the pre-change binary is pre-existing flakiness, not a
   regression (analog_clock precedent: identical 2/2/3 reaction counts on
   the pre-hook binary — borderline app, not a hook regression).
5. **Crashes get mechanisms, not counts.** A crash fixed without
   understanding the mechanism is a crash hidden. Every documented crash
   fix in the project history carries its mechanism and usually a
   regression test.

## 3. The behavioral scanner

`tools/corpus_behavior.py` runs every fap headless for a few seconds of
virtual time and classifies:

```sh
python3 tools/corpus_behavior.py ~/.cache/narval-fap-corpus/resources/apps \
    --cli build/unicorn/narval --slices 300 --jobs 8 \
    --interactive --json scan.json
```

**`--interactive` is not optional for comparable results.** Without it the
scanner does not inject the input sequence and everything misclassifies as
"running" — a scan once produced 987/1010 phantom "running" this way,
including a false 971-delta panic. Every historical comparison in this
project uses the interactive rotating-input scan at slices=300.

Classes:

- **interactive** — verifiably reacts to input (frame changes keyed to
  injected events);
- **frozen** — alive (timers/work pump) but no input reaction — mostly
  hardware-faithful waiting, partly scanner blind spots (one-item menus,
  left/right dialogs, static clock faces);
- **running** — executing, neither blocked nor classifiable by reactions;
- **blank** — runs but framebuffer stays empty;
- **exited** — clean exit within the window (correct for applets) or scan
  artifact — triaged manually;
- **crash** — runtime fault;
- **animated** — frames advance without input.

The corpus itself lives at `~/.cache/narval-fap-corpus/resources/apps`
(1010 applications, category subdirectories), fetched by
`tools/corpus_fetch.py` — GPL binaries, never committed to the repo.

## 4. Regression verification methodology

The standard pipeline after any behavioral change:

1. full corpus scan with the fixed configuration (above);
2. diff against the pre-change scan: every status transition is a suspect;
3. each suspect reproduces manually with a targeted CLI run
   (`NARVAL_INPUT_SCRIPT`, traces) on the new binary;
4. confirmed-bad suspects reproduce on the pre-change binary — if they
   reproduce identically there, they are pre-existing flakiness or
   borderline applications, and the scan delta is noise;
5. only what fails on new AND passes on old is a regression — fix before
   commit or document with mechanism.

Borderline applications exist: apps whose behavior depends on exact
interleaving timing flip between states across runs. Know them before
diffing.

## 5. Current corpus state

Latest validated scan (2025-12-18, post performance-work, interactive
rotating-input, slices=300):

```text
interactive  858       — reacts to input verifiably (borderline noise ±few)
frozen       108       — predominantly hardware-faithful waiting, triaged §7
running        16      — alive, unclassifiable by reactions
blank          14      — triaged, see below
exited         13      — correct applet exits + scan artifacts, triaged
crash           0      — crash-free since the gui-record round
animated        1
```

Total live-and-correct: ~875 of 1010 (~87%). Scan-to-scan noise of ±1-3 in
interactive/frozen is normal — borderline apps flip with interleaving.
The numbers above are a snapshot; the methodology, not the digits, is the
invariant.

## 6. Documented crashes

The corpus is crash-free as of the gui-record round: **plugin_demo** —
the last one — dereferenced the gui record through a fork-sdk layout;
the resolution (materialize + register, both halves load-bearing) and
the furious_birds control experiments are in `abi.md` §8.

Crash history lessons encoded as rules live in the relevant docs:
blackjack (heap recycling → zero-fill policy, `memory.md`), input_settings
(record materialization, `abi.md`), hid_ble (`bt_profile_start` must
invoke guest constructors, `hardware-services.md`), sigdiary
(use-after-free race the hardware always wins → tombstone model,
`memory.md`), f0_claude_remote (stale queued draw firing after teardown
freed its view port — the work-queue validate gate,
`execution-model.md` §8).

## 7. Classified non-crash states

**Frozen cluster**: systematically triaged (108 apps, profiled by tail
api-call shape). The class is heterogeneous — NO systemic crack exists;
the distribution: hardware-faithful waiting dominates (GPIO bit-bang
loops on `furi_hal_gpio`/`furi_delay_us`, queue-polling for peripheral
events that never arrive — pc_monitor/sensors; IR/BLE/USB/UART pairing),
data-file dependence in the scan context (dnd* viewers read their /ext
documents), slow-render artifacts (avocado_zero repaints thousands of
`canvas_draw_dot` per frame — too compute-dense for the scan budget, a
performance-class artifact rather than a logic freeze), and scanner
blind spots verified as classes: one-item menus (no visible reaction),
dialogs navigating on left/right instead of ok, static clock faces.
Games in the class were the highest-value suspects (no hardware needed);
input delivery to them is byte-correct and callbacks verifiably execute
— the non-reaction is internal application logic, crackable only per-app
at low value density. Negative result, deliberately not re-litigated:
before picking a frozen app to reverse, check here whether its shape is
already explained.

**Exited cluster**: hardware-dependent applets exit on missing
peripherals/config files (hardware-faithful), missing data files
(twentyq), applet-model applications (appsearch). Individually triaged.

## 8. The blank-cluster triage

Fifteen blank applications decompose into four classes (full details in
`hardware-services.md` §9):

- **truthful blank** — hardware absent on Android (mic/radio/devboard/
  speaker): gs1_rfid_parser, si4713tuner, wav_recorder, wifi_mapping,
  flipperpwn, sam ×4;
- **compute-density** — continuous guest compute, performance class:
  deadzone, mode7_demo, cfw_app;
- **event-gated dispatchers** — SOLVED as a class: bt_settings froze on
  the unconsumed bt service-api queue (synchronous consumer pattern,
  `abi.md` §8), blackhat wedged in the incoherent otg state machine
  (enable accepted, disabled forever). Both render and navigate now;
  blackhat's remaining blank end-state in scans is the documented
  expansion-UART hardware-wait once input enters its devboard scenes —
  correct, not a freeze;
- **complex emulation** — tama_p1: ROM loads correctly, but the worker
  waits for thread flags never set — deep-reverse territory.

The compute-density class motivated the hook-cost inversion and pump-loop
work documented in `execution-model.md`; the remaining performance frontier
is documented there as well.
