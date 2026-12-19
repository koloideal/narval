# Development: build, verify, diagnose

Builds, tests, the CLI surface, the diagnostic environment variables, and
the Python tooling. Read before your first change; consult whenever
debugging.

## Contents

1. [Builds and tests](#1-builds-and-tests)
2. [Pre-commit verification](#2-pre-commit-verification)
3. [The CLI](#3-the-cli)
4. [Input scripting](#4-input-scripting)
5. [Diagnostic environment variables](#5-diagnostic-environment-variables)
6. [Diagnostic signatures](#6-diagnostic-signatures)
7. [Corpus tooling](#7-corpus-tooling)
8. [IDE / clangd](#8-ide--clangd)
9. [The firmware reference clone](#9-the-firmware-reference-clone)

---

## 1. Builds and tests

```sh
# desktop core + cli + tests (the working build)
cmake -S . -B build/unicorn -DCMAKE_BUILD_TYPE=Debug
cmake --build build/unicorn -j
ctest --test-dir build/unicorn --output-on-failure

# android
cd android && gradle assembleDebug
```

The test suite is 24 GoogleTest files / 158 test cases at last count —
all green is the commit gate. CI runs both the core tests and an
`android-compile` job in parallel on every push. Unicorn builds through
CMake FetchContent pinned to tag `v2.1.4`, ARM backend only
(`UNICORN_ARCH=arm`); `NARVAL_WITH_UNICORN` can be OFF for pure
loader/unit builds.

For C++ changes, keeping the code ASan/UBSan-clean in a separate debug
build is desirable.

## 2. Pre-commit verification

```sh
ctest --test-dir build/unicorn            # all green — mandatory
cd android && gradle assembleDebug        # when android/ or JNI touched
```

Behavioral changes to runtime/scheduler/gui/services additionally want a
corpus scan (see `compatibility.md` §3-4) — expensive but it is the only
meaningful compatibility signal. Architecture decisions must be documented
in the same change that makes them (project rule).

## 3. The CLI

```text
narval info <file.fap> [--json]   inspect ELF, manifest, imports, relocations
narval load <file.fap> [--lenient|--compatibility|--strict]
                                  validate the full memory/relocation path
narval run <file.fap> [--trace]   execute headless with virtual time
narval hash <symbol>              print the GNU hash of an API symbol
```

First diagnostic for any misbehaving app: `narval info <fap> --json` →
`missing_symbols` — lenient stubs returning zero where a handle is expected
kill applications late and deep.

A `run` executes 60 slices by default (extend with `NARVAL_SLICES`), each
slice advancing virtual time by 10ms with a 20k-instruction budget. Final
framebuffer goes to `NARVAL_FB_OUT` as PBM P4 when set.

## 4. Input scripting

`NARVAL_INPUT_SCRIPT` is a comma-separated token list:

```text
<slice>:<key>            realistic tap — press edge at <slice>, release two
                         slices later; the press model synthesizes the
                         firmware Short event exactly like hardware
<slice>:<key>:press      hold — press edge with no auto-release
<slice>:<key>:release    explicit release edge
<slice>:<key>:short|long|repeat   typed event directly
```

Keys: `up down left right ok back`. Example — enter a game, move, exit:

```sh
NARVAL_INPUT_SCRIPT="5:ok,20:right,21:right,60:back:press,62:back:release" \
NARVAL_SLICES=120 NARVAL_FB_OUT=/tmp/frame.pbm \
  build/unicorn/narval run app.fap
```

## 5. Diagnostic environment variables

Verified inventory, grouped by purpose:

**Execution tracing**
| Variable | Effect |
|---|---|
| `NARVAL_TRACE_API` | every API call with argument registers, plus work-item executions |
| `NARVAL_TRACE_RESULTS` | return values after each dispatch (with TRACE_API) |
| `NARVAL_TRACE_STUBS` | stubbed imports actually reached |
| `NARVAL_TRACE_FLOW` | ring buffer of recent guest PCs, dumped on faults |
| `NARVAL_PC_SAMPLE=N` | print guest pc every N instructions — localize spins without a full trace |
| `NARVAL_DUMP_IMPORTS` | dump variable placements |
| `NARVAL_TRACE_PRINTF` | guest printf formatting |

**Runtime internals**
| Variable | Effect |
|---|---|
| `NARVAL_TRACE_QUEUE` | queue operations incl. hex message dumps; main-wait evaluation |
| `NARVAL_TRACE_WAIT` | wait satisfaction / blocking |
| `NARVAL_TRACE_MUTEX` | mutex acquire/release/handoff |
| `NARVAL_TRACE_TIMER` | timer lifecycle and expiry |
| `NARVAL_TRACE_PUMP` | gui pump decisions |
| `NARVAL_TRACE_INPUT` | input routing/injection |
| `NARVAL_TRACE_MERGE` | framebuffer diff-merge statistics |
| `NARVAL_TRACE_LAYOUT` | section placement decisions |
| `NARVAL_TRACE_STORAGE` | storage operations |
| `NARVAL_TRACE_FILEBROWSER` | file browser flows |
| `NARVAL_TRACE_NFC` | nfc service internals |

**Performance measurement**
| Tool | Effect |
|---|---|
| `narval bench <fap> [seconds]` | wall-clock throughput benchmark: tight pump loop, reports insn/s and pumps/s. The only honest way to compare perf changes — slice-scaled instruction counting masks real throughput. |
| `NARVAL_PERF` | per-window breakdown: pump time distribution (work/threads/main) — note the per-dispatch chrono instrumentation in execute_context distorts release builds heavily (observer effect), trust only the bench line. |

**Build type warning**: the default dev build (`build/unicorn` without an explicit
`CMAKE_BUILD_TYPE`) is Debug — qemu/unicorn translation is ~7x slower than
Release (mode7_demo measured 0.66M vs 4.4M insn/s). Perf measurements are only
meaningful against a Release tree (`cmake -B build/release -DCMAKE_BUILD_TYPE=Release`);
behavioral scans are unaffected either way. The release APKs are NOT affected —
AGP builds native code optimized for the release variant.

**Watchpoints**
| Variable | Effect |
|---|---|
| `NARVAL_WATCH_ADDR=0x...` | memory write watch at address |
| `NARVAL_WATCH_READ` | also watch reads |
| `NARVAL_WATCH_VALUE=0x...` | break when a specific value is written |
| `NARVAL_POLL_ADDR=0x...` | poll a word per instruction, print changes with pc |

**Framebuffer / run control**
| Variable | Effect |
|---|---|
| `NARVAL_SLICES` | slice count override (default 60) |
| `NARVAL_FB_OUT` | final framebuffer PBM path |
| `NARVAL_FB_STREAM` | stream every published frame to a file |
| `NARVAL_FB_HASH` | print frame hashes per slice |
| `NARVAL_INPUT_SCRIPT` | scripted input, see above |
| `NARVAL_STORAGE_ROOT` | vfs backing root |

**Hardware injection / mocks**
| Variable | Effect |
|---|---|
| `NARVAL_INJECT_NFC_AT=<slice>` | present test iso14443-3a card (uid 04DEADBEEF) |
| `NARVAL_NFC_ISO` / `NARVAL_NFC_CLASSIC` | card type variants |
| `NARVAL_NFC_MOCK_ISODEP` | mock IsoDep bridge |
| `NARVAL_NFC_MOCK_CLASSIC` | mock Mifare Classic operation bridge — factory keys auth, deterministic memory, persistent writes |
| `NARVAL_BLE_MOCK` | mock BLE bridge |
| `NARVAL_BLE_CONNECT_AT` / `NARVAL_BLE_RX_AT` / `NARVAL_BLE_RX_HEX` | scripted BLE events |
| `NARVAL_BLE_AUTOCONFIRM` | auto-confirm indications in mock |

**Deep debugging**
`NARVAL_DEBUG_ICON` / `NARVAL_DEBUG_PLUGINS` / `NARVAL_DEBUG_STR` /
`NARVAL_DEBUG_VDRAW` / `NARVAL_DEBUG_XBM` — per-subsystem verbose internals.

## 6. Diagnostic signatures

Crash shapes and what they mean (each entry cost a real investigation):

| Signature | Meaning |
|---|---|
| fault read at tiny address (0x4, 0x8, index+offset) | inverted callback argument order — integer passed where struct pointer belongs |
| pc=0, lr=0, sp in heap region, zeroed stack | clobbered suspended continuation — invoke_sync stack-slot bookkeeping |
| pc = ASCII bytes | recycled heap garbage in a function-pointer slot |
| jump into `0xde01de`-ish bytes | function thunk dereferenced as a struct — unmaterialized vtable backing |
| fault just past a variable backing | backing struct too small or wrong layout — the runtime diagnostic prints the nearest import name automatically |
| app exits within two slices without drawing | false wait satisfaction — a satisfier answered a foreign `wait.reason` |
| frozen app, scanner-healthy scan loop | scanner report ABI width wrong (byte enums!) or inner/outer poller confusion |
| direct-viewport app never draws first frame | missing initial redraw on `gui_add_view_port` attach, or redraw-before-callback ordering race |
| parser-driven app crashes deep in embedded data | lost endptr writeback in `strtol`/`strtoul` family |
| compressed icons decode to empty | heatshrink backreferences must index the zero-filled circular window, not emitted output |
| app renders fine but ignores all buttons | wrong input pipeline assumption — pubsub subscribers never install viewport input callbacks |
| CPU exception on first imported call, no obvious cause | thunks placed in the peripheral/XN window `0x40000000..` — Cortex-M fetch is impossible there |
| glyphs missing, "weak" rendering | bitmap font width must be measured, never hardcoded |

## 7. Corpus tooling

```text
tools/corpus_fetch.py       download the catalog corpus into the cache
tools/corpus_compat.py      static import-level analysis — histograms of
                            implemented/stubbed/missing across the corpus
tools/corpus_behavior.py    behavioral scan — the compatibility truth
                            (ALWAYS with --interactive, see compatibility.md)
tools/extract_u8g2_fonts.py regenerate u8g2_font_data.inc from firmware sources
tools/extract_firmware_icons.py   firmware icon extraction
tools/generate_banner.py / generate_launcher_icon.py   brand assets
```

Corpus location: `~/.cache/narval-fap-corpus/resources/apps` (1010 faps in
category directories). GPL binaries — never committed.

## 8. IDE / clangd

clangd reads real compilation databases through machine-local gitignored
symlinks: repo-root `compile_commands.json` → `build/unicorn/...` for
desktop, `android/app/src/main/cpp/compile_commands.json` → the NDK build's
`.cxx/...` for JNI. Details and the regeneration procedure are in
`android.md` §9.

## 9. The firmware reference clone

`~/.cache/flipperzero-firmware` is a shallow clone of the firmware — the
argument-order/layout/signature reference for every API implementation.
**Never fetch firmware sources from the internet and never implement from
intuition**: verify against the local clone before writing the handler.
The canonical incident class — argument order that compiles fine and kills
silently — is documented in `abi.md` §2.
