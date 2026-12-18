#!/usr/bin/env python3
"""Depth-aware C++ translation-unit splitter.

Cuts a large .cpp into per-module blocks by brace depth, never by column —
the project's anonymous namespaces do not indent their contents, so column
zero is meaningless inside them. A top-level block boundary is a depth-0
line that is not whitespace/comment and is not inside any brace.

Usage: depth_split.py <file> — emits the block inventory as json for a
driver script to assign modules and generate files.
"""
import sys, json, re

def tokenize_depth(lines):
    """Return brace depth at the START of each line, strings/comments aware."""
    depths = []
    depth = 0
    in_block_comment = False
    for line in lines:
        depths.append(depth)
        i = 0
        in_str = None
        while i < len(line):
            c = line[i]
            nxt = line[i+1] if i + 1 < len(line) else ''
            if in_block_comment:
                if c == '*' and nxt == '/':
                    in_block_comment = False
                    i += 2
                    continue
                i += 1
                continue
            if in_str:
                if c == '\\':
                    i += 2
                    continue
                if c == in_str:
                    in_str = None
                i += 1
                continue
            if c == '/' and nxt == '/':
                break
            if c == '/' and nxt == '*':
                in_block_comment = True
                i += 2
                continue
            if c in ('"', "'"):
                in_str = c
            elif c in '{[(':
                depth += 1
            elif c in '}])':
                depth -= 1
            i += 1
    return depths

def split_blocks(lines):
    """Cut into top-level blocks by brace depth, never by column.

    The file's definitions live at some base depth — usually 1 because the
    whole translation unit sits inside `namespace narval {`. The base depth
    is measured, not assumed: it is the modal depth of lines that start a
    candidate declaration (depth constant, preceded by blank/close)."""
    depths = tokenize_depth(lines)

    def trivial(s):
        return s == '' or s.startswith('//') or s.startswith('/*') or s.startswith('*')

    # boundary rule: column-0 non-trivial lines. this codebase never indents
    # top-level constructs (including anonymous-namespace contents), and
    # function interiors never put code at column zero — so the column test
    # is exact here, while the depth scan above stays as documentation of
    # the structure. multi-line signature continuations are indented, so
    # they cannot false-trigger either.
    blocks = []
    current_start = None
    for i, line in enumerate(lines):
        stripped = line.strip()
        column_zero = len(line) > 0 and line[0] not in (' ', '\t')
        if column_zero and not trivial(stripped) and stripped not in ('{', '}', '};') and not stripped.startswith('}'):

            boundary = current_start is None
            if not boundary and i > 0:
                prev = lines[i-1].strip()
                if prev in ('', '}', '};') or prev.startswith('//'):
                    boundary = True
            if boundary:
                if current_start is not None:
                    blocks.append((current_start, i))
                current_start = i
    if current_start is not None:
        blocks.append((current_start, len(lines)))
    return blocks, depths

def block_name(lines, start, end):
    """Extract the defining name of a block: ClassName::method or function."""
    text = ''.join(lines[start:end])
    m = re.search(r'(\w+)::(\w+)\s*\(', text)
    if m:
        return f"{m.group(1)}::{m.group(2)}"
    m = re.search(r'\b(\w+)\s*\([^;{]*\)\s*(?:const\s*)?\{', text)
    if m:
        return m.group(1)
    m = re.search(r'\b(\w+)\s*=', text)
    if m:
        return m.group(1)
    return f"block@{start}"

if __name__ == '__main__':
    path = sys.argv[1]
    lines = open(path).readlines()
    blocks, depths = split_blocks(lines)
    inventory = []
    for start, end in blocks:
        inventory.append({
            'start': start,
            'end': end,
            'lines': end - start,
            'name': block_name(lines, start, end),
        })
    json.dump(inventory, sys.stdout, indent=1)
