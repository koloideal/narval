"""Behavioral corpus scan: run every fap headless and classify the outcome.

Import-level loadability is not compatibility (AGENTS.md 4.5.3). This runs
each app through the CLI for a few seconds of virtual time with an "ok"
tap, then records: exit status, runtime error, framebuffer ink, and which
stubbed imports were actually reached.

    python3 tools/corpus_behavior.py <corpus-root> [--cli build/unicorn/narval]
        [--slices 300] [--jobs 8] [--json out.json] [--filter Games]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def ink_of(pbm: Path) -> int:
    try:
        data = pbm.read_bytes()
    except OSError:
        return -1
    body = data.split(b"\n", 2)[-1]
    return sum(bin(byte).count("1") for byte in body)



def rotating_script(slices: int) -> str:
    keys = ["ok", "down", "up", "right", "left"]
    tokens = []
    step = 25
    for i, at in enumerate(range(20, slices - 10, step)):
        tokens.append(f"{at}:{keys[i % len(keys)]}")
    return ",".join(tokens)

def run_one(cli: str, fap: Path, slices: int, interactive: bool = False) -> dict:
    with tempfile.TemporaryDirectory() as tmp:
        pbm = Path(tmp) / "fb.pbm"
        env = dict(os.environ)
        env.update({
            "NARVAL_SLICES": str(slices),
            "NARVAL_FB_OUT": str(pbm),
            "NARVAL_TRACE_STUBS": "1",
            # Rotating keys across the whole slice budget: fixed scripts at the
            # start miss apps with long intros (startup tunes blocking input
            # firmware-faithfully, slow compute boot) and apps whose control
            # scheme differs from the default key order (knit_counter clamps
            # down at zero but reacts to up). Reaction windows stay per-press,
            # so an app only counts interactive if a frame change follows
            # some press within 8 slices of it.
            "NARVAL_INPUT_SCRIPT": os.environ.get(
                "CB_INPUT_SCRIPT",
                rotating_script(slices) if interactive else "100:ok"),
            "NARVAL_FB_HASH": "1",
        })
        try:
            # Bytes, not text: apps can print uninitialized-memory garbage
            # (the heap is deliberately nonzero), which must not kill the scan.
            proc = subprocess.run([cli, "run", str(fap)], env=env, capture_output=True, timeout=120)
            out = proc.stdout.decode("utf-8", errors="replace")
            err = proc.stderr.decode("utf-8", errors="replace")
            code = proc.returncode
        except subprocess.TimeoutExpired:
            return {"path": str(fap), "status": "timeout", "error": "", "ink": -1, "stubs": []}
        stubs = sorted(set(re.findall(r"^\[stub\] (\S+)", err, re.M)))
        error = ""
        for line in (err + out).splitlines():
            if line.startswith(("runtime error:", "load error:", "cpu error:", "error:")):
                error = line
                break
        if code == 4:
            status = "load_error"
        elif code != 0 or error:
            status = "crash"
        elif "finished" in out:
            status = "exited"
        else:
            status = "running"
        ink = ink_of(pbm)
        hashes = {}
        for match in re.finditer(r"^fbhash: slice (\d+) hash=([0-9a-f]+)", out, re.M):
            hashes[int(match.group(1))] = match.group(2)
        distinct = len(set(hashes.values()))
        # "blank" must mean nothing was ever drawn, not "the final frame is
        # empty": apps whose content is transient (gameoflife seeds a field
        # that Conway rules kill within one generation) produce several
        # distinct frames and must not be misclassified as render-broken.
        if status == "running" and ink == 0 and distinct <= 1:
            status = "blank"


        reactions = 0
        if interactive and hashes:
            input_slices = sorted(
                int(token.split(":")[0])
                for token in env["NARVAL_INPUT_SCRIPT"].split(",")
                if ":" in token and token.split(":")[0].isdigit())
            ordered = sorted(hashes.items())
            for input_slice in input_slices:
                before = None
                window = []
                for slice_no, h in ordered:
                    if slice_no <= input_slice:
                        before = h
                    elif slice_no <= input_slice + 8:
                        window.append(h)
                # Reaction latency spans the release edge plus a redraw cycle,
                # so any hash change inside the window counts, not the first.
                if before is not None and any(h != before for h in window):
                    reactions += 1

        if interactive and status == "running":
            if reactions > 0:
                status = "interactive"
            elif distinct > 4:
                status = "animated"
            elif distinct <= 2:
                status = "frozen"

        return {
            "path": str(fap), "status": status, "error": error, "ink": ink,
            "stubs": stubs, "distinct_frames": distinct, "reactions": reactions,
        }


def normalize(error: str) -> str:
    error = re.sub(r"0x[0-9a-fA-F]+|\b[0-9a-f]{8}\b", "<addr>", error)
    return re.sub(r"while running \S+", "while running <work>", error)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("root", type=Path)
    parser.add_argument("--cli", default="build/unicorn/narval")
    parser.add_argument("--slices", type=int, default=300)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--filter", default="")
    parser.add_argument("--interactive", action="store_true")
    args = parser.parse_args()

    faps = sorted(p for p in args.root.rglob("*.fap") if args.filter in str(p))
    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda f: run_one(args.cli, f, args.slices, args.interactive), faps))

    statuses = Counter(r["status"] for r in results)
    errors = Counter(normalize(r["error"]) for r in results if r["status"] == "crash")
    stub_hits = Counter(s for r in results for s in r["stubs"])
    print(f"apps: {len(results)}")
    for status, count in statuses.most_common():
        print(f"  {status:<11} {count}")
    print("\ncrash signatures:")
    for error, count in errors.most_common(25):
        print(f"  {count:4}  {error}")
    if args.interactive:
        reactive = sum(1 for r in results if r.get("reactions", 0) > 0)
        print(f"\ninput-reactive apps: {reactive}/{len(results)}")

    print("\nstubbed imports reached at runtime (apps):")
    for name, count in stub_hits.most_common(60):
        print(f"  {count:4}  {name}")
    if args.json:
        args.json.write_text(json.dumps(results, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
