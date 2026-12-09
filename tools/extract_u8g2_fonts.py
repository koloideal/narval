#!/usr/bin/env python3
"""Extracts u8g2 font bitmap data from a u8g2_fonts.c source file into a C++ data file.

The fonts are part of u8g2 (BSD 2-clause, (c) 2016 olikraus@gmail.com), the same
bitmap data the Flipper Zero firmware links against. Keeping the extraction scripted
means the committed tables are reproducible from the upstream source.
"""

import re
import sys
from dataclasses import dataclass
from pathlib import Path

FONTS = {
    "u8g2_font_helvB08_tr": "font_helvB08",
    "u8g2_font_haxrcorp4089_tr": "font_haxrcorp4089",
    "u8g2_font_profont11_mr": "font_profont11",
    "u8g2_font_profont22_tn": "font_profont22",
}

HEADER = """// u8g2 bitmap font data, extracted verbatim from u8g2_fonts.c (BSD 2-clause,
// (c) 2016 olikraus@gmail.com) — the exact glyph bitmaps the Flipper Zero firmware
// renders with. Do not edit by hand; regenerate with tools/extract_u8g2_fonts.py.
//
// u8g2 license notice: redistribution in source form retains the above copyright
// notice and the BSD disclaimer; see docs/technical.md for provenance details.

#include <array>
#include <cstdint>

namespace narval::fonts {

"""


@dataclass
class ExtractedFont:
    upstream_name: str
    cpp_name: str
    data: bytes


def decode_c_string_literal(text: str) -> bytes:
    out = bytearray()
    i = 0
    while i < len(text):
        ch = text[i]
        if ch != "\\":
            out.append(ord(ch))
            i += 1
            continue
        i += 1
        esc = text[i]
        if esc in "01234567":
            digits = esc
            i += 1
            while i < len(text) and len(digits) < 3 and text[i] in "01234567":
                digits += text[i]
                i += 1
            out.append(int(digits, 8) & 0xFF)
        elif esc == "x":
            i += 1
            digits = ""
            while i < len(text) and text[i] in "0123456789abcdefABCDEF":
                digits += text[i]
                i += 1
            out.append(int(digits, 16) & 0xFF)
        else:
            simple = {"n": 10, "t": 9, "r": 13, "0": 0, "\\": 92, '"': 34}
            out.append(simple.get(esc, ord(esc)))
            i += 1
    return bytes(out)


def scan_array_literals(source: str, start: int) -> list[str]:
    literals: list[str] = []
    i = start
    in_str = False
    esc = False
    current: list[str] = []
    while i < len(source):
        ch = source[i]
        if in_str:
            if esc:
                current.append(ch)
                esc = False
            elif ch == "\\":
                current.append(ch)
                esc = True
            elif ch == '"':
                in_str = False
                literals.append("".join(current))
                current = []
            else:
                current.append(ch)
        else:
            if ch == '"':
                in_str = True
            elif ch == ";":
                return literals
        i += 1
    raise ValueError("array terminator not found")


def extract_font(source: str, upstream_name: str) -> bytes:
    declaration = re.search(rf"const uint8_t {upstream_name}\[\d+\][^=]*=", source)
    if declaration is None:
        raise ValueError(f"font array not found: {upstream_name}")
    data = bytearray()
    for literal in scan_array_literals(source, declaration.end()):
        data += decode_c_string_literal(literal)
    declared = re.search(rf"{upstream_name}\[(\d+)\]", source)
    if declared is not None:
        declared_size = int(declared.group(1))
        if len(data) > declared_size:
            raise ValueError(
                f"{upstream_name}: decoded {len(data)} bytes, array declares {declared_size}"
            )
        # C array-from-string initializers include the implicit trailing NUL
        # when the declared size has room for it; bdfconv sizes rely on that.
        data += bytes(declared_size - len(data))
    return bytes(data)


def format_array(data: bytes) -> str:
    lines = []
    for row in range(0, len(data), 16):
        chunk = data[row : row + 16]
        lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in chunk) + ",")
    return "\n".join(lines)


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: extract_u8g2_fonts.py <u8g2_fonts.c> <output.cpp>", file=sys.stderr)
        return 2
    source = Path(sys.argv[1]).read_text(encoding="latin-1")
    out = [HEADER]
    for upstream_name, cpp_name in FONTS.items():
        data = extract_font(source, upstream_name)
        out.append(
            f"inline constexpr std::array<std::uint8_t, {len(data)}> {cpp_name} = {{\n"
            f"{format_array(data)}\n}};\n\n"
        )
        print(f"{upstream_name}: {len(data)} bytes")
    out.append("} // namespace narval::fonts\n")
    Path(sys.argv[2]).write_text("".join(out), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
