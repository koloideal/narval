# Hardware services

NFC, Bluetooth, infrared, sub-GHz, lfrfid, and the MMIO/peripheral model.
This document explains how Narval decides what "hardware support" even
means for a device that does not exist, how the bridges to real Android
radios are built, and why the frozen states of whole application classes
are correct behavior rather than bugs.

## Contents

1. [What hardware fidelity means in an HLE runtime](#1-what-hardware-fidelity-means-in-an-hle-runtime)
2. [The threading model every bridge obeys](#2-the-threading-model-every-bridge-obeys)
3. [NFC: the deep one](#3-nfc-the-deep-one)
4. [Bluetooth: the serial profile](#4-bluetooth-the-serial-profile)
5. [Bluetooth: HID through the GATT capture layer](#5-bluetooth-hid-through-the-gatt-capture-layer)
6. [Infrared: the reference bridge](#6-infrared-the-reference-bridge)
7. [Sub-GHz and lfrfid: correct emptiness](#7-sub-ghz-and-lfrfid-correct-emptiness)
8. [MMIO: when applications touch silicon](#8-mmio-when-applications-touch-silicon)
9. [Verdicts: the frozen and blank clusters](#9-verdicts-the-frozen-and-blank-clusters)

---

## 1. What hardware fidelity means in an HLE runtime

On a real Flipper the NFC radio, the sub-GHz transceiver, the IR LED and
the GPIO header physically exist. An application asking for them never
gets "no such device" — it gets a working device in an empty world: no
card in the field, no signal on the air, nothing wired to the pins. Most
applications are written to degrade gracefully in exactly that world,
because that is the world users actually have most of the time.

Narval's default posture reproduces this: hardware absence is never an
initialization error, and the default backend is "device present, nothing
attached". Above that floor sit three levels where reality allows them:
scripted backends for tests, live bridges to the Android radios where the
phone hardware truthfully supports them (NFC reader mode, BLE peripheral,
IR blaster), and — not built, but not precluded — a bridge proxying
operations to a real Flipper.

Underneath everything stands one inviolable rule, learned the hard way:
**truthful negatives only**. Returning success for work that never happened
is worse than an honest error, because the application walks the success
branch into uninitialized data and dies somewhere unrelated. The trap is
structural: firmware error enums consistently use `0 = None = success`,
so a careless `return_zero` fabricates success without anyone writing the
word "success". The identity.fap crash — application parsing an empty
rx-buffer as a real card answer — is the canonical incident, and it is why
every partial bridge in this codebase errors truthfully on the operations
it does not cover, and why confirmations of things that failed (a BLE
indication that timed out) never fire.

## 2. The threading model every bridge obeys

Every hardware bridge crosses the same boundary: Android delivers events
on binder threads, while guest memory and the work queue may only be
touched on the runtime thread. The pattern that solves it is uniform, and
deviating from it has produced deadlock or corruption every time.

Inbound (Android → guest): binder callbacks only *record field state*
under their own small mutex. Materialization into guest memory — events,
poller state machines, work items — happens in the service's `pump`, which
`runtime_host` invokes every slice alongside the GUI pump. This placement
matters: events must flow while the application sits blocked in
`view_dispatcher_run`, which is where dispatcher applications spend their
entire lives.

Outbound (guest → Android): blocking calls hold the bridge mutex for
their whole duration. A BLE indication waits up to two seconds for the
central's ack; an NFC transceive waits for the card. This blocking is not
a defect — it is *truthful*, because real air-interface frames cost the
same milliseconds on hardware, and applications' timing assumptions are
calibrated to that.

The asymmetry is the point: inbound callbacks must never take the pump
mutex, because the pump thread may itself be blocked inside an outbound
call waiting for exactly the callback that is trying to take the mutex.
Nested locking here is mutual deadlock — the classic shape being
`sendIndication` waiting for the `onNotificationSent` that delivers its
own tx-confirm.

Failure posture is uniform too: timeout, permission denied, unsupported
hardware → log plus inertness, never crash. Vendor quirks and appops
revocation are unpredictable, so every system call on the Android side
sits behind try/catch.

## 3. NFC: the deep one

NFC is the richest hardware surface in the corpus — 84 of 105 NFC/RFID
applications use the API — and the one where the bridge design space is
most interesting, because the Android phone genuinely has a compatible
radio. What Narval implements is the correct object model plus live
slices driven by real cards the phone actually sees.

### How a scan reaches the guest

The path starts with the scanner report ABI, and it is a showcase for why
width discipline matters. `NfcScannerEvent` travels by value: type in r0,
protocol count in r1, a pointer to the protocol array in r2, context in
r3. The array entries are single bytes — firmware builds with
`-fshort-enums` and applications iterate the array with `ldrb`, computing
its end as base plus count. An implementation that writes word-sized
entries produces something insidious: the base protocol's upper zero bytes
shadow the specific protocols behind them, the application never selects
the right poller, and nothing crashes — the scan loop looks perfectly
healthy while going nowhere. cepas_reader was the application that proved
this, and the lesson generalizes: in event structures the width question
is not a detail, it is the mechanism.

Once the scanner reports, applications walk the protocol tree with
`nfc_protocol_get_parent/has_parent` — a static table copied from firmware
`nfc_protocol.c` — choosing the most specific protocol available, then
start the matching poller. The poller surface keeps the firmware's
two-object structure: the inner protocol-instance handle is distinct from
the outer poller handle, appears in events, and carries the transaction
surface. `NfcCommand` returns are captured and honored with their full
semantics — Stop ends the session, Reset re-arms activation, Continue
re-emits after a 100 ms virtual-time guard.

### The ultralight emulator — and why it is not a live bridge

The first instinct for txrx is bridging every frame to the Android
`NfcA.transceive`. It does not work as a base layer, for a structural
reason: poller state machines run hundreds of roundtrips per second on
the runtime thread, while `transceive` is blocking binder I/O. A
live-per-frame bridge would mean cross-thread blocking on every frame of
every poll — the scheduler would drown.

So the base layer is a card emulator inside the NFC service. At detection
time Android reads up to 48 ultralight pages up front — plain transceive
READ 0x30, four pages per read, stopping at the first error, because
running off the end of the card's memory is the normal way to find that
end — and injects the memory image along with uid/atqa/sak. The emulator
then answers txrx locally from the image: READ returns exactly 16 bytes
of payload.

The frame layout here was almost gotten wrong, and the correction is
worth understanding because it is the kind of fact that only the firmware
source can settle. CRC does not travel in the buffer: the standard-frame
level validates CRC "in hardware" and reports validity through the error
code, while the guest requires exactly
`sizeof(MfUltralightPageReadCommandData) == 16` bytes and rejects longer
frames as protocol errors. The initial implementation appended CRC to rx
and was caught by cross-checking against upstream
`mf_ultralight_poller.c` — which is also where a genuinely counterintuitive
hardware truth lives: the write path *expects* a CRC error as the ACK
signal, because ultralight ACK is a 4-bit nibble transmitted without CRC.
HALT correctly produces card silence (Timeout, empty buffer), unknown
commands produce honest Timeout, and everything degrades gracefully:
Mifare Classic cards answer uid-only because unauthenticated READ gets no
answer, which is exactly what hardware does.

### The live transceive bridge — the layer snapshots cannot be

Snapshot emulation has a principled ceiling: interactive commands.
Crypto1 authentication is a nonce handshake, APDUs are dynamic, writes
change state — no frozen image can answer any of these. So the second
layer inverts the first: with a live card in field, all txrx go live. The
NfcReader keeps the connection open after probing, and the native bridge
synchronously calls the Kotlin transceive from the runtime thread — the
blocking being, once again, truthful timing.

The subtle part is frame semantics, because the two txrx flavors differ:
standard frames pass through as-is, while raw txrx frames carry the
guest-computed CRC which must be stripped before transmission (the
Android radio appends its own) and a computed CRC appended to the
response. And there is deliberately **no fallback to the snapshot after a
live refusal** — answering a command the living card just rejected would
be fabrication, the one sin this subsystem exists to avoid. An empty
bridge answer is a timeout, and a timeout is the card's truth.

The frame-level bridge has one principled ceiling, and it is Mifare
Classic's crypto1. The encrypted phase does not just encrypt the data
bytes — it encrypts the *parity bits* too: firmware computes each parity
as `filter(odd) ^ odd_parity(plaintext)`, so the parity on the wire is
deliberately not the odd parity of the transmitted byte. Byte-oriented
host radios generate parity in hardware per ISO 14443-3A and expose no
control over it — Android's `NfcA.transceive` included. The auth frames
therefore physically cannot be forwarded: the first two handshake frames
are plaintext and cross fine, but the reader's encrypted answer can never
be put on the wire correctly, and the handshake dies there. This is not a
missing API in narval — it is why every stock-Android NFC application in
existence uses the high-level `MifareClassic` tech API instead. How the
subsystem honestly backs Classic anyway is a later section.

### iso14443-4a: the thin bridge done right

T=CL cards are fully backed, and the design is a lesson in recognizing
when two systems hide the same complexity. SAK bit 0x20 is the rf-truth
for T=CL capability. Activation is synthesized host-side with exact
firmware layout — `Iso14443_4aData` carries a pointer to the embedded 3a
struct at offset 0, ATS bytes at +4..+8, and a null t1_tk because the
SimpleArray internals are never dereferenced by guest code (the accessor
is native). The honest part: ATS scalar timing fields stay zero, because
Android does not expose raw ATS, and fabricating timing parameters would
be lying; historical bytes come through `IsoDep.historicalBytes`, which
is real.

`send_block` is a payload-in/payload-out bridge to Android IsoDep. The
block protocol — PCB bytes, chaining, WTX — is invisible to the caller on
both sides: firmware encodes it inside `send_block`, Android inside the
NFC controller. When both sides hide the same machinery, the bridge is
thin and the semantics match one-to-one. The one real trade-off is a
platform constraint: Android allows a single tech connection per tag, so
T=CL cards get an IsoDep session *instead of* raw NfcA. In practice the
exclusion is clean because ultralight/classic cards never carry IsoDep;
true hybrids of the mifare-plus class are the documented casualty.

### The ultralight poller chain — the state machine moves host-side

Everything described so far involved the application driving transaction
primitives itself. The dominant pattern in real applications is different —
fifty NFC applications in the corpus import the generic poller surface and
expect firmware to run the protocol state machine for them: allocate
`nfc_poller_alloc(nfc, NfcProtocolMfUltralight)`, start it with a callback,
and receive *already-read cards*. In firmware that state machine lives in
`lib/nfc`, linked into firmware rather than into the application — which
makes it host-side territory in narval, and it is now implemented as one.

The chain replicates `mf_ultralight_poller.c` state by state. Activation
begins exactly like firmware's idle state: the card's iso14443-3a data is
copied into the poller-owned `MfUltralightData` base block, and the
application receives `RequestMode` — an event whose data union is
deliberately *writable* guest memory, because the application answers by
overwriting the mode byte and the machine reads the answer back. Since all
three modes share the read phase, the read executes synchronously when the
callback answer arrives: GET_VERSION, type inference through the firmware
table, signature when the feature set advertises it, then the page loop —
stride-4 reads exploiting the full 16-byte answer, observably identical to
firmware's one-page-at-a-time loop because reads are idempotent, at a
quarter of the live-bridge round trips. Then `ReadSuccess` (or `ReadFailed`
when not even the first page answered) is emitted with the filled data
object, the application consumes it, and the machine falls back to idle for
the next poll cycle — continuous scanning, exactly like firmware.

The `MfUltralightData` struct in guest memory follows the firmware layout
computed from C rules rather than guessed: 2112 bytes, with the byte-packed
version at offset 5 and signature at 13, the counter unions re-aligning to
4 at offset 48, pages at 63, and the u16 read/total counters at 2104 after
the odd-sized page array. `-fshort-enums` makes every enum a single byte —
the type field at offset 4, the event type in the event struct, the mode in
the union. The allocation size question looks trivial and is not: an
earlier power-of-two guess of 2048 would have silently truncated the tail
pages of every NTAG216 image, because applications write into the struct's
deepest offsets during normal operation.

The sync api — `mf_ultralight_poller_sync_read_card` and family — is in
firmware a blocking composition over this same machinery driven by thread
flags. Blocking is a timing detail; the contract is the filled data object
plus the error code. So the sync layer executes the identical host read
synchronously inside the api call, ami_tool being the first application to
walk this path end-to-end: alloc, sync read, uid consumed, free. The
poller-level command operations (`mf_ultralight_poller_read_page` and
family) are single frame exchanges against the same backing, for
applications that drive transactions inside their own callbacks.

Two deliberate honesty boundaries live inside the read engine. First,
PWD_AUTH cannot be answered by the snapshot emulator: password bytes are
masked in any image read off real silicon, so an answered authentication
would be invention rather than emulation. The consequence is a faithful
reproduction of firmware's locked-card shape — for password-capable types
without successful auth, `pages_read` stops two pages short of
`pages_total`, hiding the pwd/pack pages exactly as firmware hides them.
With the live bridge, factory cards answer the default password for real
and the full count survives. Second, writes are dynamic state mutations
the snapshot cannot honor — they answer timeout unless the live bridge
carries them, and ultralight ACK being a 4-bit nibble makes the frame
semantics genuinely different from reads.

The write continuation past `ReadSuccess` is implemented state-by-state:
write mode emits `RequestWriteData`, the application answers with a
pointer to its prepared image, the firmware check chain runs verbatim —
type mismatch, password protection (with the honest twist that the
card's own AUTH0 byte decides whether protection is active at all,
because blank-card writes are the actual use case), static and dynamic
lock bits — and then pages 4..end mutate the backing, so writing
applications complete with `WriteSuccess` and re-reads observe the new
content. The snapshot backing is a writable virtual card throughout:
WRITE commands mutate the image, counters and tearing flags answer the
fresh-card truth (zero) instead of timing out, and out-of-range read
start pages NAK like silicon — the correction that makes firmware's own
NTAG203 probe work, so the GET_VERSION-less detection chain now resolves
NTAG203 honestly instead of collapsing every versionless card to Origin.

What the chain deliberately does not implement: the dict-attack
continuation and the UL-C authentication family. The reasoning is
economic rather than technical: dict-attack against the snapshot backing
is circular — narval defines the virtual card's password, so attacking
it tests nothing — while attack against physical silicon flows through
the live bridge, where frames already forward truthfully and the missing
piece is only the RequestKey event loop. UL-C is 3DES mutual
authentication, exotic cards at high depth. Both remain available work
if a real application demonstrates the need, but password-auth emulation
for the snapshot is invention-adjacent by construction — the password
bytes are masked in any image read off real silicon.

### Mifare Classic data objects

Where Classic data is concerned, the object is not an opaque container
but the exact firmware struct in guest memory — layout verified against
`mf_classic.h`, sizeof 4152, with the embedded iso3a pointer, the type
enum (one byte, padding-aware), key masks, and the full 256-block array.
The pure-data surface is fully implemented, and it is a museum of
width-and-signature traps: sector geometry helpers take only sector/block
in r0 — a type parameter never existed, confirmed both by disassembling
the metroflip call site and by the upstream refactoring commit that
removed it; the third argument of `set_block_read` is a *pointer to a
16-byte block*, not a bool; trailer copying takes only access bits 6..9.

### Mifare Classic sync operations — the operation-level bridge

Since frame-level forwarding is impossible for Classic (the parity
ceiling above), the bridge inverts the usual direction of compromise:
it sits at *operation* level, the exact abstraction stock Android
exposes natively. `android.nfc.tech.MifareClassic` performs the crypto1
handshake inside the NFC controller — the silicon-level crypto support
is precisely what the high-level API exists for — so the bridge is three
functors: `auth(sector, key_type, key)`, `read(block)`, `write(block,
data)`. Host-side compositions then replicate the firmware sync contract
one-to-one: `sync_read_block` is auth + read, `sync_write_block` is auth
+ write, `sync_auth` standalone, all with the firmware error enum
semantics (None/NotPresent/Protocol/Auth/Timeout — auth failure is Auth,
a missing card or missing bridge is NotPresent, never a fabricated
success).

`sync_detect_type` deserves its own paragraph because it deviates from
the firmware method honestly. Firmware probes interactively — it attempts
nonce collection at the geometrically distinguishing blocks (62 for 1k,
254 for 4k) and the first success fixes the type. That probe is
impossible through an operation-level backing — Android does not expose
bare nonce exchange — and unnecessary: the SAK the card itself presented
at activation carries the same information (0x08=1k, 0x18=4k, 0x09=mini),
which is what every high-level tooling in existence uses. Plus-family
SAKs stay honestly indeterminate: their size does not live in the SAK,
so the answer is a Protocol error rather than a guess.

What this backing cannot do is equally documented. The attack surface is
physically unreachable: `sync_collect_nt`, nested authentication, the
hardnested nonce capture — all of them need frame-level control that
stock Android radios do not offer, so key-cracking applications (mfkey
class) receive honest errors rather than fabricated nonces. The
auth-context out-argument of `sync_auth` (which in firmware carries the
captured nt/nr/at triple) is left untouched for the same reason — the
data does not exist on this side of the controller. And the asynchronous
Classic poller chain — the scan-state machine that drives the detection
event loop — remains unimplemented, so scanner-driven applications that
expect poller events rather than sync calls still stall; that is the
next slice.

### What remains open

Scanner reporting remains SAK-driven rather than techList-driven: sak zero
earns the ultralight protocol entry, the classic SAKs earn classic, bit
0x20 earns iso14443-4a. The report widens only together with the backing.
The classic entry is backed now — through the operation-level bridge for
sync operations — but the asynchronous classic poller chain (the scan
loop the standalone poller drives) still has no host state machine, so
applications structured around poller events rather than sync calls do
not complete their read flow yet.
Card emulation mode is unreachable on stock Android and not planned.
`nfc_device_get_data` returns null; device-data objects are not full
containers. The device-data layer that does exist — `.nfc` parse and
serialize, load/save, uid get/set with real guest-heap backing — works
host-only and needs no hardware.

The Android bridge itself carries one lifecycle rule that cost a
debugging session: **the NFC permission must be in the manifest**.
`enableReaderMode` registers a callback the framework re-arms on every
activity resume, and without the permission the process dies with a
SecurityException inside framework code that no try/catch of ours can
intercept. Details live in `android.md`.

For CLI verification, `NARVAL_INJECT_NFC_AT=<slice>` presents a synthetic
iso14443-3a card, and `[work] nfc scanner detected exec` /
`[work] nfc poller ready exec` in a `NARVAL_TRACE_API=1` run are the
reference heartbeat of a working scan-to-poll chain.

## 4. Bluetooth: the serial profile

67 of 1010 corpus applications import bt/ble symbols. The serial slice is
live end-to-end through an Android BLE peripheral, and its architecture
shows the HLE seam philosophy at its cleanest: the phone *can* actually
be a BLE peripheral, so the bridge is marshalling, not emulation.

On the host side `BtService` implements the firmware surface (a correct
empty backend when no bridge is attached). On the Android side
`BlePeripheral` is a Kotlin GATT server plus advertiser. Between them
sits the `BleSerialBridge` port with exactly the operations the firmware
serial profile needs: start/stop advertising, send_indication
blocking-until-ack, flow credit updates, rpc activity, disconnect. The
Flipper serial service uuid advertises connectable; rx/tx/flow-control/
rpc-status characteristics carry encrypted permissions and exact firmware
credit semantics — big-endian uint32, decrement-only, refill through
`notify_buffer_is_empty`. Get the credit arithmetic wrong and the central
starves without any error anywhere — this is firmware behavior replicated
at the bit level because applications depend on it.

The profile is single-link: one central, and a second connection attempt
honestly disconnects. Indications are strictly serialized one-in-flight
with a ~2 second timeout that returns false and — critically — does not
fire tx_confirmed, because fabricating data-sent is the forbidden lie.
`bt_set_status_changed_callback` fires Connected/Advertising on real
central transitions through the pump, so applications that show pairing
UI see real state. What remains consciously open: pairing/bonding is
Android-managed through the encrypted permissions rather than modeled in
narval (the keys storage stays empty), and the battery/device-info
services are stubs the hogp spec does not require.

## 5. Bluetooth: HID through the GATT capture layer

HID-over-GATT posed a different kind of problem, and its solution is one
of the most instructive designs in the codebase. The naive approach —
implementing a HID profile host-side — turns out to be unnecessary,
because of how applications are built: the HID service code is *inlined
into each fap*. The application itself constructs the service, the
characteristics, the report map. The only host seam is the narrow trio
`ble_gatt_service_add` / `characteristic_init` / `characteristic_update`.
Everything above them is guest code running as designed.

So the capture layer mirrors firmware `gatt.c` instead of reimplementing
HID. `service_add` writes its out-param — noting that the fifth argument
is stack-marshalled per AAPCS, a detail that is invisible until you check.
`characteristic_init` malloc-copies the 36-byte params struct into guest
heap, with a layout verified empirically against the static tables inside
hid_ble.fap: uuid16 little-endian at +0x10, a bitfield byte at +0x20
packing data_prop_type/is_variable/uuid_type in two-bit fields in ARM
little-endian bit order, props/security/mask at +0x21..+0x23.
`characteristic_update` either reads the fixed pointer with
source-override or synchronously invokes the guest's data callback.

One more rule had to be learned destructively, and it generalizes beyond
Bluetooth: **`bt_profile_start` must invoke guest code**. Firmware's
`furi_hal_bt_start_app` calls `template->start(params)` — and that start
function is the profile constructor, statically linked guest code that
allocates the real `BleProfileHid` with its report buffers and service
handles. The early implementation fabricated a generic struct instead of
calling the constructor. Nothing crashed at the seam; the first `kb_press`
died on a `furi_check` deep inside, because every buffer the inline
accessors dereference was never allocated. The correct semantics: read
the start function pointer from the template, `invoke_sync` it, return
what it returns. The general rule, now documented everywhere it applies:
when firmware synchronously invokes a guest callback, narval must
synchronously invoke it too — fabricating the result skips the guest's
own invariant construction, and the bill arrives later, elsewhere,
unlabeled.

On the Android side, captured services materialize into the real GATT
server: the pending service flushes at the next service_add or
startAdvertising, CCCDs are auto-added for notify characteristics, and
Report Reference descriptors (0x2908) are synthesized positionally —
exactly right for firmware-shaped HID, heuristic for exotic layouts
(descriptor_params capture is the documented gap). Inbound writes —
protocol mode, control point — are v1 ack-and-store; dispatching those
events into the guest is future work.

Verification so far is mock-bridge level: the composite report map (140
bytes, keyboard+mouse+consumer) and live keyboard reports — a space
press/release, keycode 0x2c, generated by pressing ok in the emulator —
arrive at the bridge boundary byte-exact. Pairing against a real PC is
the documented manual-test debt.

## 6. Infrared: the reference bridge

IR is the architecturally cleanest bridge, and the reason is a
convergence lucky enough to design around: every IR application —
including ones with statically linked lib/infrared — ultimately funnels
through `furi_hal_infrared_async_tx`, feeding the hal one (duration,
level) pair per data-callback call. Implement the hal level and coverage
is complete by construction; no protocol knowledge needed anywhere in the
host.

The pump is synchronous: `async_tx_start` drives the guest callback
through invoke_sync until LastDone (capped at 10000 edges), assembling
the stream into an IrTransmission — carrier frequency, durations,
starting level. There is no real interrupt timing, but there does not
need to be: encoder state is deterministic across a transmission, so the
stream content is bit-identical to what firmware would emit.
`wait_termination` is therefore always already-done, which is not a lie —
the transmission really is complete by the time the pump returns.

The Android side barely deserves the name emulation:
`ConsumerIrManager.transmit(freq, pattern)` accepts the same shape of
carrier-plus-durations stream the Flipper produces, so the bridge is
pure marshalling. One physical detail matters: a space-first stream gets
a leading mark of exactly one carrier cycle — invisible to the receiver
hardware but preserving the alternation phase the format requires. Phones
without a blaster get the correct empty backend. The RX path is an empty
backend permanently, because no Android hardware exposes IR reception —
callbacks are accepted and never fire, which is precisely correct.

Two ABI details worth remembering: the duty cycle arrives in s0, not an
r-register — hard-float AAPCS is unforgiving about float arguments — and
`infrared_send` at the protocol level (NEC/Samsung/…) is deliberately
unimplemented, because it would require host-side protocol encoders.
Applications that link the encoder statically are unaffected; importers
are a documented gap rather than a silent no-op.

## 7. Sub-GHz and lfrfid: correct emptiness

These subsystems illustrate what the empty-backend floor means when done
thoroughly. Sub-GHz implements the object lifecycles of environment,
receiver, transmitter and worker — plus firmware-exact blocks math,
because applications compute on it: reverse_key with its 64-bit AAPCS
return, crc8, add_bit. What it does not do is receive or transmit
anything, because there is no truthful radio model on Android — the
protocol registry answers count zero, decoder and encoder vtable slots
are never invoked.

lfrfid goes deeper because its data plane is host-implementable:
protocol_dict works generically — the host reads constant ProtocolBase
fields directly from the application's own guest memory, so any
firmware-shaped table works without per-protocol host code — and
`lfrfid_protocols` materializes as an imported variable of 26 guest
structs with constants extracted verbatim from firmware. Key files
round-trip in real FlipperFormat, so save/load workflows genuinely work.
What remains shallow is per-protocol rendering (render_uid/render_data
do not format) and the advanced bit_buffer operations — empty level,
truthfully reported.

## 8. MMIO: when applications touch silicon

A class of applications bypasses the firmware API entirely and pokes
STM32 registers through LL drivers. Without a peripheral model they die
on the unmapped peripheral window — the first crash shape this class
produced. The model that exists now is deliberately shallow but
structurally honest: an `MmioDevice` interface behind
`CpuEngine::map_mmio`, two windows mapped by `PeripheralService` (the
STM32 peripheral region and the PPB at 0xE0000000), a sparse register
file, and plausible identity values where software probes them — CPUID
`0x410FC241` says Cortex-M4 r1p1 because that is what the silicon would
say.

The timer block goes one level deeper because applications genuinely use
it: `LL_TIM_Init`/`LL_TIM_OC_Init` read the guest init struct at its real
offsets and program PSC/ARR/RCR/CNT/SR into the register file, and the
counter registers tick on virtual clock at 64000 ticks per millisecond.
Interrupt registration becomes a standard guest work item. GPIO input
works through the real STM32 pin addresses — button state is an honest
IDR read through the same register file, not a parallel virtual bank —
so even applications that read buttons through raw registers rather than
the input service see correct state.

SPI and I2C sit at the correct empty floor: transactions fail truthfully,
rx buffers are never written — matching a real Flipper with nothing on
the bus. The exception is probe-level booleans, where applications crash
themselves on "device not responding"; those answer present, a tension
documented with the rest of the probe surface in `abi.md`.

## 9. Verdicts: the frozen and blank clusters

Whole application classes have been investigated to closure. These
verdicts are documented so they are not re-litigated without new
evidence.

**The GPIO frozen cluster** — 47 applications — decomposes by imports
into a majority that honestly waits for external hardware (bitbang, SPI,
i2c, pwm, combinations) and one cluster with a different shape: the ten
UART applications. UART is the only one where a backend would even change
*where* the application freezes — but no truthful model exists, because
Android phones have no expansion UART and RX data would never arrive.
Implementing a stub would move the freeze, not remove it. The decision
is explicit: `furi_hal_uart` is implemented neither as bridge nor as
stub-backend, and the frozen state of these applications is correct.

**The blank cluster** — 15 applications — decomposes into four classes
with different natures. Truthful blanks (gs1_rfid, si4713tuner,
wav_recorder, wifi_mapping, flipperpwn, the four sam speech-synth
variants) wait for hardware pipelines Android physically lacks —
microphone, radio tuner, devboard, speaker path. Compute-density blanks
(deadzone, mode7_demo, cfw_app) are not stuck at all — they compute
continuously, and their visibility is a performance question rather than
a correctness one; this class is what motivated the hook-cost inversion
and pump-loop work documented in `execution-model.md`. Event-gated
dispatchers are a solved class: bt_settings froze before its first frame
because the private half of bt_api.c is compiled into the fap and posts
BtMessages into the service queue nobody consumed — the synchronous
consumer pattern documented in `abi.md` §8 unblocked it, and the menu now
renders with real content. blackhat's startup gate was different but the
same nature: it loops `furi_hal_power_enable_otg`/`is_otg_enabled`
waiting for the 5v line, and narval's incoherent original state machine
(accept the enable, report disabled forever) wedged it. State tracking
fixed the loop — the menu renders and navigates — though pressing into
its main function still hits the expansion-UART wall documented above,
which is the correct honest end state for a devboard app on a phone. And tama_p1 stands alone: its ROM loads correctly — all 12288
bytes embedded in `.fapassets` — but the emulation worker waits for
thread flags that nothing in the trace ever sets, a handshake failure in
deep-reverse territory.

**Earlier blank-cluster lessons** complete the picture: hardware-wait is
not a bug even when it looks total (video_game_module_tool waits for the
external Video Game Module exactly as on hardware); compute-heavy boot is
a scanner artifact, not a blank — deadzone chews through millions of
instructions of soft-float double math in its neural-net initialization
before the first frame, and renders fine given a long enough budget. The
methodological point generalizes: before declaring anything broken, run
it long, and check what it is actually waiting for.
