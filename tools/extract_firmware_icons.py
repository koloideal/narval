"""Extract built-in firmware icons from a flipper firmware ELF.

Apps import icons as variables (I_ButtonLeft_4x7, I_WarningDolphin_45x42...)
pointing at firmware `struct Icon` records in .rodata:

    u16 width; u16 height; u8 frame_count; u8 frame_rate; pad16;
    const uint8_t* const* frames;   // @+8, array of frame_count pointers

Frame data is compress-format bytes (flag byte + heatshrink or raw) that
canvas_draw_bitmap already decodes at runtime — the extraction only needs
exact bytes, sizes come from consecutive symbol boundaries.

Emits core/src/services/firmware_icons_data.inc with a static table the
gui service uses to materialize imported icon variables in guest memory.

    python3 tools/extract_firmware_icons.py <firmware.elf> <out.inc>
"""
import re
import struct
import subprocess
import sys
from pathlib import Path


def read_symbols(elf: Path) -> dict[str, int]:
    out = subprocess.run(["nm", str(elf)], capture_output=True, text=True)
    symbols = {}
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in ("R", "r", "D", "d"):
            symbols[parts[2]] = int(parts[0], 16)
    return symbols


def read_rodata(elf: Path) -> tuple[int, bytes]:
    """Returns (.rodata VMA, contents). Host objcopy refuses ARM elfs, so the
    section is carved straight out of the file using the objdump-reported
    file offset."""
    headers = subprocess.run(["objdump", "-h", str(elf)], capture_output=True, text=True).stdout
    lines = headers.splitlines()
    for index, line in enumerate(lines):
        m = re.match(r"\s*\d+\s+\.rodata\s+([0-9a-f]+)\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)", line)
        if m:
            size = int(m.group(1), 16)
            vma = int(m.group(2), 16)
            file_off = int(m.group(3), 16)
            with elf.open("rb") as handle:
                handle.seek(file_off)
                return vma, handle.read(size)
    raise RuntimeError("no .rodata section found")


def main() -> int:
    elf = Path(sys.argv[1])
    out_path = Path(sys.argv[2])
    symbols = read_symbols(elf)
    vma, rodata = read_rodata(elf)

    def read_at(addr: int, size: int) -> bytes:
        off = addr - vma
        if off < 0 or off + size > len(rodata):
            raise RuntimeError(f"read out of rodata: {addr:#x}")
        return rodata[off:off + size]

    sorted_addrs = sorted(symbols.values())

    def next_symbol_after(addr: int) -> int:
        for candidate in sorted_addrs:
            if candidate > addr:
                return candidate
        return vma + len(rodata)

    # Public icons: I_Name symbols that are NOT the _I_ internal arrays.
    public = {
        name: addr for name, addr in symbols.items()
        if name.startswith("I_") and not name.startswith("_I_")
    }

    icons = []
    skipped = []
    for name, addr in sorted(public.items(), key=lambda kv: kv[1]):
        try:
            header = read_at(addr, 12)
        except RuntimeError:
            skipped.append((name, "struct outside .rodata"))
            continue
        width, height = struct.unpack_from("<HH", header, 0)
        frame_count = header[4]
        frame_rate = header[5]
        frames_ptr = struct.unpack_from("<I", header, 8)[0]
        if width == 0 or height == 0 or width > 256 or height > 128 or frame_count == 0 or frame_count > 32:
            skipped.append((name, f"implausible header w{width} h{height} fc{frame_count}"))
            continue
        try:
            array_bytes = read_at(frames_ptr, frame_count * 4)
        except RuntimeError:
            skipped.append((name, "frame array outside .rodata"))
            continue
        frame_ptrs = struct.unpack(f"<{frame_count}I", array_bytes)
        frames = []
        ok = True
        for fp in frame_ptrs:
            end = next_symbol_after(fp)
            size = end - fp
            if size <= 0 or size > 8192:
                # Fall back: no upper symbol boundary inside reason — take
                # the decoded-bitmap raw upper bound. Garbage tail bytes are
                # never consumed by the decoder.
                size = min(end - fp, 2048)
            if size <= 0:
                ok = False
                break
            try:
                frames.append(read_at(fp, size))
            except RuntimeError:
                ok = False
                break
        if not ok:
            skipped.append((name, "frame data outside .rodata"))
            continue
        icons.append({
            "name": name,
            "width": width,
            "height": height,
            "frame_count": frame_count,
            "frame_rate": frame_rate,
            "frames": frames,
        })

    # --- notification messages and sequences -------------------------------
    # message_* are {u32 type, u32/float value, ...} structs (16 bytes copied,
    # the service reads type@0, value@4, volume@8). sequence_* are NULL-
    # terminated arrays of message pointers; messages may be anonymous statics
    # shared between sequences, so they are keyed by address.
    message_symbols = {
        name: addr for name, addr in symbols.items() if name.startswith("message_")
    }
    sequence_symbols = {
        name: addr for name, addr in symbols.items() if name.startswith("sequence_")
    }

    messages_by_addr: dict[int, dict] = {}

    def message_at(addr: int) -> dict:
        if addr in messages_by_addr:
            return messages_by_addr[addr]
        named = next((n for n, a in message_symbols.items() if a == addr), None)
        raw = read_at(addr, 16)
        entry = {
            "addr": addr,
            "name": named if named else f"anon_{addr:x}",
            "bytes": raw,
        }
        messages_by_addr[addr] = entry
        return entry

    sequences = []
    for name, addr in sorted(sequence_symbols.items(), key=lambda kv: kv[1]):
        entries = []
        valid = True
        for index in range(64):
            try:
                pointer = struct.unpack("<I", read_at(addr + index * 4, 4))[0]
            except RuntimeError:
                valid = False
                break
            if pointer == 0:
                break
            # Message structs are small type-tagged records; anything whose
            # first word is not a small type is not a message — the symbol
            # was probably misidentified as a sequence.
            if not (vma <= pointer < vma + len(rodata)):
                valid = False
                break
            try:
                type_word = struct.unpack("<I", read_at(pointer, 4))[0]
            except RuntimeError:
                valid = False
                break
            if type_word > 32:
                valid = False
                break
            entries.append(message_at(pointer))
        if valid and entries:
            sequences.append({"name": name, "messages": entries})

    # Messages imported directly but referenced by no sequence still matter;
    # validate them the same way — some message_* symbols are functions.
    for name, addr in sorted(message_symbols.items(), key=lambda kv: kv[1]):
        try:
            type_word = struct.unpack("<I", read_at(addr, 4))[0]
        except RuntimeError:
            continue
        if type_word <= 32:
            message_at(addr)

    messages = sorted(messages_by_addr.values(), key=lambda m: m["addr"])

    lines = []
    lines.append("// Generated by tools/extract_firmware_icons.py — do not edit.")
    lines.append("// Firmware built-in icon payloads, compress-format frame bytes,")
    lines.append("// plus notification message/sequence content extracted verbatim.")
    lines.append("")
    arrays = []
    entries = []
    total_bytes = 0
    for index, icon in enumerate(icons):
        flat = bytearray()
        offsets = []
        for frame in icon["frames"]:
            offsets.append(len(flat))
            flat += frame
        array_name = f"icon_data_{index}"
        offsets_name = f"icon_offsets_{index}"
        hex_bytes = ",".join(f"0x{byte:02x}" for byte in flat)
        arrays.append(f"static const std::uint8_t {array_name}[] = {{{hex_bytes}}};")
        arrays.append(
            f"static const std::uint32_t {offsets_name}[] = {{{','.join(str(o) for o in offsets)}}};"
        )
        entries.append(
            f'    {{"{icon["name"]}", {icon["width"]}, {icon["height"]}, '
            f'{icon["frame_count"]}, {icon["frame_rate"]}, {array_name}, {offsets_name}, '
            f"{len(flat)}}},"
        )
        total_bytes += len(flat)
    lines += arrays
    lines.append("")
    lines.append("static const FirmwareIconData kFirmwareIcons[] = {")
    lines += entries
    lines.append("};")
    lines.append(f"static const std::uint32_t kFirmwareIconsCount = {len(entries)};")
    lines.append("")

    # --- notification emission ---------------------------------------------
    blob = bytearray()
    message_offsets: dict[int, int] = {}
    for message in messages:
        message_offsets[message["addr"]] = len(blob)
        blob += message["bytes"]
    hex_blob = ",".join(f"0x{byte:02x}" for byte in blob)
    lines.append(f"static const std::uint8_t message_blob[] = {{{hex_blob}}};")
    lines.append("")
    lines.append("static const FirmwareMessageData kFirmwareMessages[] = {")
    for message in messages:
        if message["name"].startswith("anon_"):
            continue
        lines.append(f'    {{"{message["name"]}", {message_offsets[message["addr"]]}}},')
    lines.append("};")
    named_count = sum(1 for m in messages if not m["name"].startswith("anon_"))
    lines.append(f"static const std::uint32_t kFirmwareMessagesCount = {named_count};")
    lines.append("")
    sequence_entries = []
    for index, sequence in enumerate(sequences):
        offsets = ",".join(str(message_offsets[m["addr"]]) for m in sequence["messages"])
        lines.append(f"static const std::uint32_t sequence_messages_{index}[] = {{{offsets}}};")
        sequence_entries.append(
            f'    {{"{sequence["name"]}", sequence_messages_{index}, {len(sequence["messages"])}}},'
        )
    lines.append("")
    lines.append("static const FirmwareSequenceData kFirmwareSequences[] = {")
    lines += sequence_entries
    lines.append("};")
    lines.append(f"static const std::uint32_t kFirmwareSequencesCount = {len(sequence_entries)};")
    lines.append(f"static const std::uint8_t* kFirmwareMessageBlob = message_blob;")
    lines.append("")
    out_path.write_text("\n".join(lines) + "\n")
    print(f"extracted {len(icons)} icons, {total_bytes} bytes of frame data -> {out_path}")
    if skipped:
        print(f"skipped {len(skipped)}:")
        for name, why in skipped[:10]:
            print(f"  {name}: {why}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
