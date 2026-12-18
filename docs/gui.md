# GUI: rendering, compositing, widgets, input

The visible half of the runtime: how pixels and text reach the
framebuffer exactly as firmware would produce them, how the compositor
assembles a frame from everything an application has attached, how raw
pixel-biters and proper canvas users share one screen, and how input
travels through two independent pipelines. Read before touching anything
in `core/src/services/gui/`.

## Contents

1. [The framebuffer format](#1-the-framebuffer-format)
2. [Text is an ABI](#2-text-is-an-abi)
3. [Icons, bitmaps and the heatshrink window](#3-icons-bitmaps-and-the-heatshrink-window)
4. [The compositor: one clear, many viewports](#4-the-compositor-one-clear-many-viewports)
5. [Working buffer and published frame](#5-working-buffer-and-published-frame)
6. [Canvas materialization and the diff-merge mirror](#6-canvas-materialization-and-the-diff-merge-mirror)
7. [The view pipeline: four ways to be on screen](#7-the-view-pipeline-four-ways-to-be-on-screen)
8. [Host-rendered widgets](#8-host-rendered-widgets)
9. [Input: two independent pipelines](#9-input-two-independent-pipelines)
10. [The notification LED as a state model](#10-the-notification-led-as-a-state-model)

---

## 1. The framebuffer format

The canonical format is the Flipper/u8g2 layout: 128×64, one bit per
pixel, organized in vertical pages of eight rows — a byte is a column
slice of eight pixels, LSB-first. Inside the services this format never
floats; conversion happens only at the outer boundaries. Two practical
consequences. Rotation and orientation are implemented in the pixel sink
— the single point every primitive passes through — rather than in the
font engine, so every drawing operation is covered uniformly. And the
CLI's PBM P4 export is row-major MSB-first, a *different* byte order from
the internal page format: confusing the two when visually verifying dumps
produces mirroring artifacts that look exactly like rendering bugs.

## 2. Text is an ABI

Applications do not draw text and hope — they measure. `canvas_string_width`
decides where the next element goes, baseline coordinates decide whether
two strings align, and layouts computed against one font engine visibly
fall apart under another. Text rendering is therefore a compatibility
surface with the same status as struct layouts, and the requirement is
pixel-identity with the firmware's u8g2, not similarity.

Achieving that is a matter of discipline rather than cleverness. The font
bitmaps are extracted byte-for-byte from the firmware's `u8g2_fonts.c` —
helvB08 as Primary, haxrcorp4089 as Secondary, profont11 for the keyboard,
profont22 for big numbers — by `tools/extract_u8g2_fonts.py` into a
generated include that nobody hand-edits. The decoder is an exact port:
LSB-first bit reader, offset-encoded signed fields, RLE runs that wrap at
glyph width, baseline semantics, and the final ink-width correction on
the last glyph that upstream u8g2 issues #16/#46 are about. Self-made
fonts and fixed advance widths are forbidden outright — they were the
original cause of overlapping text, and the verification loop that caught
it (comparison against official catalog screenshots) remains the standard:
divergence is acceptable in game state and iconography, never in text.

The measurement discipline extends to everything text geometry touches.
A systemic audit found an entire bug class rooted in one constant: "6
pixels per character" used for alignment, wrapping, ellipsis truncation
and button widths. Proportional fonts are not 6px wide, so centered text
drifted half a width off, wrapping cut mid-word, and
`elements_string_fit_width` truncated strings twice as early as hardware.
Every text-dependent geometry now measures the active font's real
metrics. The vertical dimension follows u8g2 baseline semantics —
AlignTop adds ascent, AlignCenter half of it — and the font switching of
popup/dialog_ex (header in Primary, body in the narrower Secondary) is
faithful because several real layouts only fit their allotted width
*because* Secondary is narrow.

## 3. Icons, bitmaps and the heatshrink window

Icons in firmware are compressed, and the compression carries a semantic
subtlety that short test vectors never reveal. The frame format is a flag
byte, reserved bytes, a u16 stream size, then a heatshrink stream —
window 8, lookahead 4, MSB-first. The canonical heatshrink window is a
circular buffer of 2^window_sz2 bytes **initialized to zeros**, not to
produced output. This matters because sparse bitmaps — mostly zeros —
compress by backreferencing the zero-filled window before any output
exists; a stream validly starts with a backreference. A decoder that
seeds the window with output gets the first backref wrong and produces
garbage that is almost, but not quite, the right icon. Validation is
visual coherence of the decoded bitmap; unit vectors too short to reach
back past the stream start prove nothing.

Two canvas functions look interchangeable and are not:
`canvas_draw_bitmap` accepts compress-format data and decodes before
blitting, while `canvas_draw_xbm` takes raw XBM with no header. Aliasing
them corrupts in both directions — null dereferences in one direction,
one-byte-shifted sprites in the other — and both failure shapes appeared
in the corpus. The XBM layout itself is row-major, LSB-first within the
byte, stride ceil(width/8).

Bitmap transparency is the other renderer trap. u8g2's default mode
(transparency=0) draws cleared bits in the *inverse* color — that is how
applications erase — while transparency=1 skips them. An engine that
ignores the mode bit leaves applications unable to erase anything they
have drawn; the mode is set through `canvas_set_bitmap_mode` and honored
in the blit.

Because draw passes have no access to guest memory (the compositor runs
host-side), icon structures are decoded **eagerly at configuration time**
— when the application calls `set_icon` or `add_element` — and cached in
the host object. This ordering constraint shapes the whole widget layer
and is the answer to the otherwise-confusing question of why icon decode
errors surface at configuration time rather than at first draw.

## 4. The compositor: one clear, many viewports

Firmware's GUI pass is a compositor: one canvas clear, then every enabled
viewport drawn in layer order onto the same canvas. Narval reproduces
this exactly, and the failure of the naive alternative explains why the
structure matters. Modeling "one work item per viewport, each clearing
first" means the last — often empty — viewport erases everything drawn
before it; mdc1200 rendered exactly zero ink that way while looking
perfectly healthy in traces. What happens instead: viewport attachment
only records layer and handle and raises `gui_pass_requested`; the pump
then performs a single pass — clear once, draw all enabled viewports in
layer order.

`view_stack` adds a dimension: it draws *all* views of the stack
bottom-to-top on one canvas, including host-widget views without guest
draw callbacks. The dispatch unifies in `dispatch_view_draw(view,
composite)` — one path for the dispatcher's current view, view-stack
layers, and dispatcher hooks. The composite flag is the semantics switch:
sole-frame views clear first, composite layers render onto scratch and
OR-merge over the existing frame. One invariant protects the frame at
all times: when dispatch finds nothing to draw, the framebuffer is left
untouched — a missing view must never erase the last valid frame. The
regression that taught this was an eager clear before the host-widget
lookup, and it took blinker, net_calculator and tonuino_writer down at
once.

The first frame has its own trigger subtlety. Firmware's
`gui_add_view_port` ends in `gui_update` — which for direct-viewport
applications that never call `view_port_update` is the *only* first-frame
path they get. Narval reproduces the implicit update rather than waiting
for explicit invalidation that never comes.

## 5. Working buffer and published frame

`framebuffer_` is a working buffer: the prepare hook of each draw item
clears it before the guest redraws, and at any random moment it may hold
a half-rendered frame. The screen — the PBM dump, the Android surface —
shows `published_frame_`, updated only when a frame completes. Readers
never touch the working buffer. The distinction sounds pedantic until the
first time a snapshot catches a clear-but-not-yet-redrawn buffer and an
hour goes into "intermittent black frames" that never existed on screen.

The prepare hook carries a second firmware behavior: `canvas_reset` runs
before every viewport draw, resetting color and font. Without the reset,
a `canvas_set_color(0)` in one callback becomes permanent — every
subsequent draw inverts — which is how dice_rm rendered a solid black
screen while drawing exactly what it meant to draw.

## 6. Canvas materialization and the diff-merge mirror

`struct Canvas` is materialized in guest memory with the framebuffer
mirror pointer at +0x34 — the u8g2 tile buffer offset — and every draw
callback receives it as arg0. This exists because of a class of
applications that never use the canvas API at all: Arduboy ports and
doom-family runtimes read +0x34 and blit 0x400 bytes of raw pixels
directly, never calling `canvas_commit`. Supporting them means treating
the guest mirror as a first-class framebuffer.

The mechanism is a pair of hooks on every draw work item. `prepare`
snapshots the host framebuffer into the guest mirror (plus the canvas
reset above). `finish` — invoked by the session when the item completes —
copies back **only the bytes the guest changed**, a diff-merge against
the snapshot baseline. The diff is the point: a blind copy would let
stale mirror bytes erase host-side canvas drawing that happened through
the API, so applications mixing raw blits and canvas calls — most of the
Arduboy family — composited incorrectly. With the merge, API drawing and
raw pixel writes combine into one coherent frame regardless of which
order they happen in.

## 7. The view pipeline: four ways to be on screen

Applications reach the screen through four attachment styles, all live in
the corpus, each with its own trap.

Direct viewports are the simplest: allocate, set callbacks, add to gui —
and remember that the first frame comes from the implicit update in
`gui_add_view_port`, not from anything the application does next.

The view dispatcher is the dominant model, and its materialization is the
deep part: `view_dispatcher_alloc` returns a pointer to a real guest-heap
struct, not a handle, because firmware-internal applications dereference
it. Two layout eras coexist — older firmware keeps the draw callback at
+0x10 where current `_i.h` has it at +0x14, and esubghz_chat reads the
old offsets — so the materialized struct follows the layout the corpus
actually reads. The struct's callback fields hold synthetic thunk
addresses pointing back into host dispatch, which creates an elegant
property: an application that saves the dispatcher's original callback
and chains to it lands back in host dispatch, exactly as it would land in
firmware's own dispatcher. Overrides installed through `*_callback_set`
route through the guest hook instead. All dispatcher arguments resolve
through both representations — pointer-map first, handle fallback —
because different applications pass different things and both are right.

view_holder accepts module views — submenu, widget — that have no guest
draw callback at all. The redraw pump must route those through the
synchronous host-draw path, or the application stays blank forever;
tama_connect and tamagometer_companion were the proof cases.

view_stack composites bottom-to-top as described above.

One scheduling rule protects all four: redraw is never gated on an empty
guest work queue. Scene-manager applications re-enqueue their tick every
slice — the queue is *never* empty — so a "wait until idle" redraw policy
starves rendering permanently. Host-widget views bypass the deferral
entirely since they draw synchronously from host state with no guest
ordering hazard.

Back navigation is unified in `emit_back_navigation`: the dispatcher's
navigation callback fires through a work item with a captured result, and
absent a consumer the runtime exits.

## 8. Host-rendered widgets

The firmware's module widgets — submenu, menu, widget, variable_item_list,
text_input, file_browser, popup, dialog_ex, text_box, loading, byte_input,
number_input, view_stack, button_menu, empty_screen — are rendered
host-side. `*_get_view` returns a view tagged with a widget kind and
handle; drawing and input run inside `GuiService` without guest callbacks.
The architecture decision behind this is leverage: the widgets are complex
firmware code with intricate layouts, and re-hosting them once covers
every application that uses them — which is most of the corpus.

The fidelity requirement, however, is unchanged: layouts replicate the
firmware `modules/*.c` sources exactly — row heights, baseline offsets,
selection boxes — because applications measure their own custom drawing
against the widgets they sit next to. byte_input implements the hex
keyboard with its byte-strip and mini-editor layers; number_input the
two-row layout with sign/enter gating; text_input validator callbacks and
autohide behavior.

Input consumption follows firmware routing precisely, and the back button
is the showcase. Inside input widgets, long and repeat back are
backspace/clear — not exit. Only an unconsumed *short* back bubbles up to
navigation. The early model where back always exits made backspace
semantics inexpressible — you could not delete a character without leaving
the screen — and the fix was consuming the event at the right level, which
is what firmware does. Two later additions fill API gaps the corpus
revealed: `text_input_show_illegal_symbols` exists as a state-holding
no-op (narval has no symbols keyboard page, but the flag is recorded), and
`variable_item_set_values_count` implements real semantics with index
clamping.

## 9. Input: two independent pipelines

Flipper input has two delivery mechanisms, and both must work because the
corpus splits between them. The first is gui routing: viewport callbacks
and the dispatcher chain. The second is the `input_events` pubsub — in
firmware, the input service publishes events there and the GUI itself is
merely one subscriber. Games with their own event loop subscribe directly
and poll a message queue; they never install a viewport input callback.
The hole signature is recognizable: an application that imports
`furi_pubsub_subscribe` and polls `furi_message_queue_get` but never calls
`view_port_input_callback_set` receives nothing unless injection publishes
into both paths — which it does, regardless of who consumed what.

How raw edges become firmware-faithful events — the 150 ms periodic timer
that turns a hold into Long, the Short-before-Release ordering, the
eight-event pre-attach buffer — is the runtime-level press model,
documented with the rest of the event machinery in `execution-model.md`.

Routing itself is consumption-ordered: modals first, then the active
view, with consumed events stopping propagation. `view_stack_input`
pushes events down the stack top-first until someone consumes; the stack
has no pop-on-back logic of its own — the back chain is exactly as deep
as the consumption chain and no deeper.

## 10. The notification LED as a state model

The status LED is not an effect but a state machine, modeled after
`notification_app.c` because applications observe it. Channel messages
stage values; delays and sequence ends apply all three channels together;
without `do_not_reset` the notification layer clears at sequence end — a
short blink extinguishes itself. The internal layer persists underneath,
visible when the notification layer is clean, and hardware blink overrides
both. Sequences queue behind the delays of earlier ones, exactly as the
firmware notification thread orders them, all on virtual clock. Android
polls `led_color()` per frame and draws the lens dark until the guest
lights it — the chassis LED on the rendered Flipper is the model's output,
not decoration.
