#!/usr/bin/env python3
"""Batch compatibility analysis of a FAP corpus against the runtime catalog.

Runs `narval info --json` for every .fap in the corpus and aggregates:
- compatibility level distribution
- histogram of missing symbols across the corpus (implementation priority)
- per-category breakdown
"""
import json
import subprocess
import sys
from collections import Counter
from pathlib import Path

def main():
    narval = sys.argv[1] if len(sys.argv) > 1 else "build/unicorn/narval"
    corpus = Path(sys.argv[2] if len(sys.argv) > 2 else
                  "/home/kolo/.cache/narval-fap-corpus/resources/apps")
    faps = sorted(corpus.rglob("*.fap"))
    print(f"corpus: {len(faps)} fap files", file=sys.stderr)

    levels = Counter()
    missing_histogram = Counter()
    per_category = {}
    loadable = []
    errors = 0

    for index, fap in enumerate(faps):
        if index % 100 == 0:
            print(f"progress: {index}/{len(faps)}", file=sys.stderr)
        try:
            out = subprocess.run(
                [narval, "info", str(fap), "--json"],
                capture_output=True, text=True, timeout=20)
            if out.returncode != 0 or not out.stdout.startswith("{"):
                errors += 1
                continue
            report = json.loads(out.stdout)
        except (subprocess.TimeoutExpired, json.JSONDecodeError):
            errors += 1
            continue

        category = fap.relative_to(corpus).parts[0]
        levels[report["level"]] += 1
        cat = per_category.setdefault(category, Counter())
        cat[report["level"]] += 1
        for symbol in report["missing_symbols"]:
            missing_histogram[symbol] += 1
        if report["missing"] == 0:
            loadable.append(str(fap.relative_to(corpus)))

    total = sum(levels.values())
    print(f"\n## corpus compatibility: {total} analyzed, {errors} failed to parse\n")
    print("### levels")
    for level, count in levels.most_common():
        print(f"  {level:22s} {count:5d}  ({100.0*count/max(total,1):.1f}%)")
    print("\n### fully loadable (no missing imports):", len(loadable))
    print("\n### missing symbol histogram (top 40)")
    for symbol, count in missing_histogram.most_common(40):
        print(f"  {count:5d}  {symbol}")
    print("\n### per-category levels")
    for category in sorted(per_category):
        parts = ", ".join(f"{lvl}={n}" for lvl, n in per_category[category].most_common())
        print(f"  {category:15s} {parts}")

if __name__ == "__main__":
    main()
