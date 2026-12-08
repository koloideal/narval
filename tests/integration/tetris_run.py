#!/usr/bin/env python3
"""Integration regression: unmodified tetris.fap must execute its interactive
lifecycle in the Narval runtime — reach the main loop, accept injected input,
process it, run full cleanup and return 0 from the entrypoint."""

import os
import subprocess
import sys
import tempfile


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: tetris_run.py <narval-cli> <test-data-dir>", file=sys.stderr)
        return 2

    cli, data_dir = sys.argv[1], sys.argv[2]
    fap = os.path.join(data_dir, "tetris.fap")
    if not os.path.isfile(fap):
        print(f"fixture missing: {fap}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory() as tmp:
        fb_path = os.path.join(tmp, "framebuffer.pbm")
        env = dict(os.environ)
        env["NARVAL_INPUT_SCRIPT"] = "5:back:long"
        env["NARVAL_FB_OUT"] = fb_path

        result = subprocess.run(
            [cli, "run", fap],
            env=env,
            capture_output=True,
            text=True,
            timeout=60,
        )
        output = result.stdout + result.stderr

        failures = []
        if result.returncode != 0:
            failures.append(f"exit code {result.returncode}")
        if "input: slice 5" not in output:
            failures.append("input injection was not logged")
        if "finished" not in output:
            failures.append("runtime did not finish")
        if "return=0" not in output:
            failures.append("entrypoint did not return 0")
        if not os.path.isfile(fb_path):
            failures.append("framebuffer export missing")
        else:
            data = open(fb_path, "rb").read()
            if not data.startswith(b"P4\n128 64\n"):
                failures.append("framebuffer has invalid PBM header")
            else:
                pixels = data.split(b"\n", 2)[2]
                nonzero = sum(1 for byte in pixels if byte != 0)
                if nonzero == 0:
                    failures.append("framebuffer is blank")

        if failures:
            print("tetris integration FAILED:")
            for failure in failures:
                print(f"  - {failure}")
            print("--- output ---")
            print(output[-2000:])
            return 1

        print("tetris integration OK: input processed, clean exit, non-blank framebuffer")
        return 0


if __name__ == "__main__":
    sys.exit(main())
