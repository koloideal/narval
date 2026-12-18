#!/usr/bin/env python3
"""Generate per-module translation units from a depth-split block inventory.

Blocks classify by the method-name rules given in the module map; non-method
blocks (helpers, data tables, structs) attach to the module of the nearest
following method block — the file's idiomatic layout declares tables just
before their consumer. Blocks matching no rule land in the fallback module.
"""
import sys, json, re
sys.path.insert(0, 'tools')
from depth_split import split_blocks, block_name

def classify(name, rules, fallback):
    for pattern, module in rules:
        if re.search(pattern, name):
            return module
    return fallback

def generate(path, rules, fallback, outdir, internal_header, module_headers):
    """rules: list of (regex, module). module_headers: extra includes per module.
    Returns report dict."""
    lines = open(path).readlines()
    blocks, depths = split_blocks(lines)
    items = []
    for start, end in blocks:
        items.append({
            'start': start, 'end': end,
            'name': block_name(lines, start, end),
            'text': ''.join(lines[start:end]),
        })
    # proximity assignment: iterate backwards, remember next method's module
    assignments = {}
    next_module = fallback
    for item in reversed(items):
        if '::' in item['name']:
            next_module = classify(item['name'], rules, fallback)
        module = classify(item['name'], rules, None)
        if module is None:
            module = next_module
        assignments[item['start']] = module
    report = {}
    for item in items:
        module = assignments[item['start']]
        report.setdefault(module, []).append(item)
    return report, items

if __name__ == '__main__':
    print("library driver — use from module-specific scripts", file=sys.stderr)
