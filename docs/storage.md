# Storage virtualization

How a Flipper application's file operations land in app-private host
storage without ever knowing they left the device: the virtual
filesystem, the aliasing layer that makes app-scoped paths work, the jail
that keeps attacker-controlled archives inside their sandbox, and the
file-format fidelity that lets real save files round-trip. Read before
touching `core/src/storage/` or `core/src/services/system/storage/`.

## Contents

1. [The virtual filesystem and its single resolve path](#1-the-virtual-filesystem-and-its-single-resolve-path)
2. [Aliasing: where `/assets` and `/data` actually go](#2-aliasing-where-assets-and-data-actually-go)
3. [The jail](#3-the-jail)
4. [Toolbox streams](#4-toolbox-streams)
5. [FlipperFormat and saved_struct](#5-flipperformat-and-saved_struct)

---

## 1. The virtual filesystem and its single resolve path

`/ext` and `/int` — the SD card and internal flash of the Flipper world —
are virtual namespaces backed by a host directory per runtime: a temp
root or `NARVAL_STORAGE_ROOT` in the CLI, the app-private files directory
on Android. The VFS models Flipper-level file and directory semantics
with Flipper-level errors; host errno never leaks through unchanged,
because applications make decisions on specific firmware error shapes.

The architectural decision that matters most is singular: everything goes
through `VirtualFilesystem::resolve`. Firmware does the same
(`storage_process_alias` is the single funnel), and the parallelism is
intentional — aliasing, jail enforcement and namespace mapping all live
in one place, audited once, with no second path for a future contributor
to accidentally take. Storage service handlers never construct host paths
themselves.

## 2. Aliasing: where `/assets` and `/data` actually go

Applications reference two app-scoped namespaces that do not exist as
such on the SD card: `/assets` for resources packaged with the app,
`/data` for its private writable state. Firmware rewrites both at the
storage layer, and narval reproduces the rewrite exactly: `/assets/x`
becomes `/ext/apps_assets/<appid>/x`, and `/data/x` becomes
`/ext/apps_data/<appid>/x` — with the data directory created on first
access, because firmware creates it on demand and applications exist that
never mkdir themselves.

The appid binding is the subtle part: it is the fap filename without
extension (with the lowercased manifest name as fallback) — the same rule
the `.fapassets` extractor uses when unpacking embedded archives at load
time. The two halves of the mechanism therefore meet exactly: the archive
lands where the alias resolves, and an application reading
`/assets/rom.bin` finds the bytes its own fap carried — tama_p1's 12 KB
embedded ROM being the proof case that this round-trip works.

## 3. The jail

The path machinery is security-critical in a way that is easy to forget:
`.fapassets` archives are attacker-controlled input, and their entries
are paths. The jail discipline has two halves. At extraction time, archive
paths are validated — absolute paths, embedded NULs, and `..` components
are rejected outright rather than normalized into compliance, because
normalizing malicious input is how validators become bypasses. At resolve
time, the joined path must end up inside its namespace root after lexical
normalization — verified by explicit comparison, not assumed from
construction. The unit tests cover the escape shapes, and they are among
the tests that must never be weakened to make a feature pass.

## 4. Toolbox streams

A naming collision in the firmware world causes real confusion, so it is
worth being explicit: the toolbox Stream API (`stream_*`,
`file_stream_*`, `string_stream_*` — the file/string abstraction from
`lib/toolbox/stream`) has nothing to do with `furi_stream_buffer_*`,
which is an RTOS IPC primitive. Both families exist in narval; mixing
their semantics corrupts both.

Narval-backed streams are an in-memory buffer with a position; file-backed
ones sync at open (content read in) and at close or free (dirty content
flushed out). This covers the real usage patterns in the corpus — config
files, save files, resource reads — without modeling write-during-read
coherence nobody uses. The detail that took a corpus app to learn:
`stream_read_line` includes the terminating `\n` in the result and skips
`\r` — exactly firmware, and exactly what line-counting parsers depend on.

## 5. FlipperFormat and saved_struct

FlipperFormat is the typed key-value text format the firmware uses for
essentially all structured files — NFC keys, sub-GHz captures, settings,
saves. It is implemented for real rather than approximated, because the
round-trip matters: lfrfid key files load and save in genuine
FlipperFormat, meaning files written by narval are readable by firmware
and vice versa. The parsing detail that defines correctness:
`flipper_format_read_string` scans lines for the `key:` prefix and the
value starts after the colon plus exactly one byte — the space. Corpus
files document this in their own comments, and off-by-one here produces
values with a leading space that fail downstream comparisons invisibly.

saved_struct is simpler and honestly self-consistent: an eight-byte
framing header — magic, version, flags, pad, timestamp — followed by raw
struct bytes. Applications only ever read what they themselves wrote, so
the format's job is framing fidelity, not migration logic; versioning
semantics beyond the header check are intentionally absent, matching what
the format actually is rather than what its name suggests.
