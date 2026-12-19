# Loader: ELF, relocations, assets, plugins

How a `.fap` file becomes a running image: what the format actually is,
why loading follows section headers, how out-of-range branches survive
through the veneer pool, how embedded assets reach the virtual
filesystem, and how the same pipeline loads `.fal` plugins at runtime.
Read before touching `core/loader` or `core/application/fap_image_loader.cpp`.

## Contents

1. [What a FAP is](#1-what-a-fap-is)
2. [Sections, not program headers](#2-sections-not-program-headers)
3. [Symbol resolution and the resolver modes](#3-symbol-resolution-and-the-resolver-modes)
4. [Relocations](#4-relocations)
5. [The veneer pool](#5-the-veneer-pool)
6. [`.fapassets` extraction](#6-fapassets-extraction)
7. [Plugin loading](#7-plugin-loading)
8. [Composite api resolver and the plugin manager](#8-composite-api-resolver-and-the-plugin-manager)
9. [The catalog truthfulness requirement](#9-the-catalog-truthfulness-requirement)
8. [The catalog truthfulness requirement](#8-the-catalog-truthfulness-requirement)

---

## 1. What a FAP is

A FAP is a 32-bit little-endian relocatable ARM ELF object — usually
`ET_REL`, EABI5. That it is *relocatable* rather than a fixed executable
is the single fact everything else follows from: there are no meaningful
program headers, all positioning happens at load time, and the loader
carries relocation responsibility that a normal executable loader never
sees.

Two custom sections make a FAP more than a bare ELF. `.fapmeta` carries
the manifest — magic `0x52474448`, manifest version (currently 1), the
API major/minor the application was built against, hardware target, stack
size, app version, display name and optional icon. And `.fapassets` is a
custom archive format for resources embedded in the binary, extracted at
load time into the virtual filesystem. One manifest field does double
duty in a way worth remembering: `stack_size == 0` is the firmware-level
marker that the file is not a standalone application but a plugin or
library — the same container format serving both roles, distinguished by
one zero.

Execution begins at an entry point invoked roughly as
`int32_t entry(void* args)` — after init arrays and static constructors
have run, with fini/destructors running at exit. The official loader
gates on API major version matching; narval's default is instead
compatibility keyed on actual imports, because what an application *uses*
predicts whether it will run far better than what it was labeled with.
That orientation is corpus-driven in general: tetris imports about 45
symbols, and fifteen early-analyzed games used about 262 unique imports
combined — so API development implements what the corpus imports in
frequency order rather than the thousands of rows the official
`api_symbols.csv` offers.

## 2. Sections, not program headers

Because the object is relocatable, loading follows section headers. The
inventory in `elf_file.cpp` classifies allocatable sections into the
memory layout — `.text`/`.rodata`/`.data`/`.bss` land contiguously in the
image window at `0x10000000`, with page-separated starts wherever
permissions differ, and `.bss` sized but byteless, zeroed after placement.
Non-alloc metadata — the two custom sections, symbol and string tables,
relocation sections — is parsed from file offsets and never enters guest
memory at all.

The permission model follows hardware truth rather than hygiene
intuition: `.rodata` is writable, because on the device the whole image
sits in RAM without MPU protection and real applications self-patch
descriptor tables in formally-readonly sections. The full reasoning lives
in `memory.md`; the loader's part is simply not to invent protections the
target platform does not have.

## 3. Symbol resolution and the resolver modes

Imports are undefined symbols in the ELF, resolved by name through the
GNU-style hash — initial `0x1505`, then `h = h * 33 + c` per byte — the
same function the official loader uses. Each resolved import is placed as
a thunk (functions) or as variable backing in guest memory (data objects).
The three resolver modes form a strictness spectrum with distinct uses:

- `strict` mimics the official loader: API major gate plus any missing
  import fails the load — useful for answering "would this run on a real
  device";
- `compatibility` is the default: the numeric version degrades to a
  warning and actual imports decide;
- `lenient` force-runs with explicit stubs and a detailed report, for
  experimentation.

The lenient mode carries a warning that has cost real debugging time: a
stub returning zero where the application expects a handle does not crash
at the boundary — the application dies twenty calls later in a place that
implicates nothing. Before debugging any runtime misbehavior, the first
step is always `narval info <fap> --json` and reading `missing_symbols`;
half the time the answer is already there.

## 4. Relocations

The applier supports a deliberate superset of the official loader's six
types, because real catalog applications use more:

| Type | Number | Notes |
|---|---|---|
| `R_ARM_NONE` | 0 | skip |
| `R_ARM_ABS32` | 2 | |
| `R_ARM_REL32` | 3 | |
| `R_ARM_TARGET1` | 38 | as ABS32 — the firmware toolchain default |
| `R_ARM_TLS_LDO32` | 42 | zero-TLS-base approximation, see below |
| `R_ARM_THM_MOVW_ABS_NC` | 47 | |
| `R_ARM_THM_MOVT_ABS` | 48 | |
| `R_ARM_THM_PC22` | 10 | call — veneer-eligible |
| `R_ARM_CALL` | 28 | veneer-eligible |
| `R_ARM_THM_JUMP24` | 30 | veneer-eligible |

MOVW/MOVT and veneers are things the official loader does not support at
all — narval is consciously wider, because the corpus needs it.

`R_ARM_TLS_LDO32` appears in about 9% of the corpus through newlib's TLS
errno. It is applied as an ABS32 approximation with zero TLS base — a
documented approximation until thread-pointer emulation exists, which
means applications depending on exact errno thread-locality can diverge
from hardware. The honesty matters more than the approximation: when such
an application misbehaves, this is the first suspect.

Flipper's custom `.fast.rel.*` sections — the compressed relocation format
newer toolchain versions emit — are implemented end-to-end: the planner
parses the version-1 record stream, gives them precedence over standard
relocation sections for the same target exactly as the official loader
does, and the applier resolves both flavors of entries (internal section
references and API-hash references, the latter matched back to the import
table). Without this, any application built with a recent SDK simply does
not load — which is most of the current catalog.

## 5. The veneer pool

Thumb-2 branch instructions reach ±16 MB. The image lives at
`0x10000000` and API thunks at `0x60000000` — over a gigabyte apart, so
no direct branch from loaded code can ever reach a thunk. The solution is
what real linkers do: the relocation applier owns a veneer pool,
page-aligned immediately after the loaded image, and every out-of-range
branch retargets to a synthesized stub — `ldr.w pc, [pc, #0]` followed by
a literal holding the target with the Thumb bit set for interworking. The
branch reaches the veneer because the veneer is near; the veneer reaches
anywhere because it loads absolute. Pool exhaustion is a hard error,
never silent truncation — a silently truncated veneer would jump into
unmapped memory with no evidence of why.

## 6. `.fapassets` extraction

The archive format is simple — magic `0x4F4C5A44`, version, directory and
file counts, a signature blob, then length-prefixed entries — and the two
correctness rules are both security-relevant. First, paths are
length-prefixed but frequently carry a trailing NUL *inside* the length;
the extractor strips it explicitly. This once "worked" only because host
file APIs truncate at NUL — accidental correctness, indistinguishable
from the real thing until the day the implementation detail shifts.
Second, paths are attacker-controlled input: absolute paths, embedded
NULs beyond the trailing one, and `..` components are rejected, not
normalized — otherwise extraction writes outside the per-app jail.

Extraction targets `<vfs>/ext/apps_assets/<appid>/` at load time,
mirroring firmware's `application_assets.c`. The appid is the fap
filename without extension — the same binding the `/assets` path alias
uses, so the two halves of the mechanism meet exactly (the full round
trip is described in `storage.md`).

## 7. Plugin loading

Plugin hosts — flipcraft, dndcharactersheet, the couple of dozen
applications importing `flipper_application_*` — load `.fal` plugins at
runtime, and narval supports this for real. The enabling insight is that
a plugin is the same relocatable ELF as a fap, down to the `.fapmeta`
manifest; the `stack_size == 0` marker is all that distinguishes it. So
the entire pipeline is reused, and what `PluginService` adds is lifetime
and namespace management: handle objects carrying bytes, manifest and
image state through alloc/preload/map_to_memory, and per-plugin memory
windows above the main image — sections at `0x11000000 + n*16 MB`, thunks
and variables in parallel windows — inside the neighborhoods the CPU
hook already watches, so execution flows into plugin code with no
additional machinery.

Two mechanisms deserve detail because they are invisible when correct.
Thunk dispatch: `ApiDispatcher::adopt_external_placements` copies the
plugin's placements — with their loader-assigned addresses — into the
synthetic list with an empty handler, where empty means "resolve by name
on hit". Without that indirection, a hit inside the plugin's thunk window
would dispatch through the main image's handlers, and every plugin API
call would reach the wrong implementation or none. And descriptor
discovery reproduces the firmware mechanism exactly rather than
approximating it: the plugin entry point is a two-instruction stub whose
embedded literal is relocated at load time into a pointer to the
`FlipperAppPluginDescriptor`, so reading the word at entry+4 after
relocations yields the descriptor address without executing anything —
the guest then reads the descriptor fields itself and calls the real
entry point, because that is what the guest would have done anyway.

What is deliberately absent: `flipper_application_alloc_thread`, a
separate pattern needing the thread model — documented gap rather than
silent failure. The manifest materialization writes into a dedicated
high-memory window because firmware returns a pointer to loader-owned
memory the guest reads directly; a handle would not fit the usage.

The verified state: dndcharactersheet works end-to-end — preload through
descriptor through plugin view rendering — and flipcraft completes its
whole map chain.

## 8. Composite api resolver and the plugin manager

The second half of plugin resolution exists because plugins import
symbols the firmware catalog cannot know: the host application's own
exports. Firmware's mechanism (lib/flipper_application/plugins/) is a
chain of hashtable interfaces — `composite_api_resolver_add` appends
`ElfApiInterface` pointers, the loader's fallback callback walks the
chain first-hit-wins after the firmware table misses. Firmware chains
resolver *callbacks* — guest code inside each exporting module — but
every shipped interface is a `HashtableApiInterface`: the elf header
(u16 major, u16 minor, callback pointer) followed by `table_cbegin` /
`table_cend` bracketing a sorted array of `{hash u32, address u32}` in
the exporter's own guest memory. The table data is the whole content,
so narval parses tables host-side at add time and never executes guest
code for resolution. `composite_api_resolver_get` returns the resolver
identity unchanged — firmware can do this because the interface struct
leads the resolver struct; narval can because handles are the identity
unit either way.

Resolution integrates at exactly the point firmware consults the chain:
`ApiImportPlanner::plan` tries the firmware catalog first (applications
add `firmware_api_interface` to the composite first, so catalog order is
authoritative), and on a miss walks the harvested chain. A chain hit
produces a `direct_guest_code` placement: the resolved address is the
exporter's real `.text` with the thumb bit, written straight into the
relocation site with no thunk materialized — execution flows into the
exporting image exactly as it does on hardware, because both images are
already dispatchable guest memory. The materializer skips direct
placements when stamping udf thunks; treating them as thunk owners
would corrupt slot zero (they allocate no cursor).

`plugin_manager_*` replaces what were bare stubs with the firmware
composition step for step (plugin_manager.c): alloc captures the appid
filter, api version and resolver — a composite handle, or a raw
hashtable interface pointer for apps that chain nothing. `load_single`
replicates the validation chain: parse, `is_plugin` (stack_size == 0),
map with the chain as extra symbols, descriptor discovery through the
entry-stub literal, then appid string equality and `ep_api_version`
equality, each failure mapping to the firmware error enum and unloading
the image. `load_all` enumerates `.fal` files in sorted order — fat
order is filesystem noise, determinism is the honest reproducible
contract — and stops at the first failure while still returning None,
because that is what the firmware loop does. `get` hands back the
descriptor pointer, `get_ep` the field at descriptor+8, duck-typed per
plugin family exactly as firmware leaves it: js modules point it at
static module descriptor structs, other families at real functions.

The verified state: elementis_zeta — a game importing 64 application-
private symbols (`bc_move_set` and family) that exist nowhere in the
firmware catalog — harvests 109 symbols from its own exported interface,
loads `ez_ui.fal` through the manager with full descriptor validation in
strict mode, consumes `get_ep`, and cycles the whole
alloc/load/consume/free round per scene. Strict-mode success there is
the causation proof: a single unresolved chain import is fatal to the
load, so the running game is evidence every private import resolved
through the harvested chain.

## 9. The catalog truthfulness requirement

A latent bug surfaced by plugins deserves recording as a design rule.
`RuntimeHost` historically initialized its API catalog with variables
only, so function imports of the main image slipped through lenient mode
into dispatcher fallback — invisible for standalone applications, fatal
for plugin preload validation, where distinguishing implemented from
missing is the entire decision. The runtime now builds its catalog from
the same symbol harvest as static inspection, so planner decisions are
truthful for all images.

The intended side effect: missing functions now surface pointedly at
first real use instead of being masked forever. When a previously-working
application newly fails at load after changes here, the right question is
not "what broke" but "did the report become honest" — newly truthful
failures look exactly like regressions until you check.
