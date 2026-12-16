"""Fetch the flipper application catalog as a local fap corpus.

The corpus is the ground truth behind every compatibility claim in this
repository (AGENTS.md 4.5.3), yet nothing in the tree said where it comes
from — until now each machine either had it or did not. This mirrors the
official catalog exactly the way the android store client does:
listing at /application, one build download per READY version using the
sdk target/api pair the catalog itself compiled against.

Usage:
    python3 tools/corpus_fetch.py <corpus-root> [--limit N] [--jobs N]

Layout produced: <corpus-root>/<category>/<alias>.fap — flat enough for
RecursiveFapScanner, grouped enough to sample per-category.
"""

import argparse
import json
import sys
import time
import urllib.error
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BASE = "https://catalog.flipperzero.one/api/v0/0"
PAGE_SIZE = 100
# The store client falls back to these coordinates when a listing entry
# carries no sdk block; most entries do carry their own.
DEFAULT_TARGET = "f7"
DEFAULT_API = "80.0"


def http_get(url: str, binary: bool = False, retries: int = 3):
    for attempt in range(retries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "narval-corpus-fetch/1.0"})
            with urllib.request.urlopen(req, timeout=60) as resp:
                data = resp.read()
            return data if binary else data.decode("utf-8")
        except (urllib.error.URLError, urllib.error.HTTPError, TimeoutError) as exc:
            if attempt == retries - 1:
                return None
            time.sleep(2 * (attempt + 1))
    return None


def list_applications() -> list[dict]:
    """Full READY listing with per-version sdk coordinates."""
    apps = []
    offset = 0
    while True:
        raw = http_get(
            f"{BASE}/application?limit={PAGE_SIZE}&offset={offset}"
            "&sort_by=updated_at&sort_order=-1"
        )
        if raw is None:
            print(f"listing fetch failed at offset {offset}", file=sys.stderr)
            break
        page = json.loads(raw)
        if not page:
            break
        for obj in page:
            version = obj.get("current_version") or {}
            if version.get("status") != "READY":
                continue
            sdk = (version.get("current_build") or {}).get("sdk") or {}
            apps.append({
                "alias": obj.get("alias") or obj.get("_id", "unknown"),
                "category": obj.get("category_id") or "misc",
                "version_uid": version.get("_id"),
                "target": sdk.get("target") or DEFAULT_TARGET,
                "api": sdk.get("api") or DEFAULT_API,
            })
        offset += len(page)
        if len(page) < PAGE_SIZE:
            break
    return apps


def fetch_one(corpus_root: Path, app: dict) -> str:
    if not app["version_uid"]:
        return "no-version"
    safe_category = "".join(c if c.isalnum() or c in "-_" else "_" for c in app["category"])
    out_dir = corpus_root / safe_category
    out_path = out_dir / f"{app['alias']}.fap"
    if out_path.exists() and out_path.stat().st_size > 0:
        return "cached"
    url = f"{BASE}/application/version/{app['version_uid']}/build/{app['target']}/{app['api']}"
    data = http_get(url, binary=True)
    # A fap is a raw ELF; anything else (json error, tar bundle, html)
    # is not corpus material. Bundles are rare enough that skipping them
    # here is deliberate — the scanner only reads .fap files anyway.
    if data is None or len(data) < 4 or data[:4] != b"\x7fELF":
        return "no-build"
    out_dir.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(data)
    return "fetched"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("corpus_root", type=Path)
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()

    print("listing catalog…", flush=True)
    apps = list_applications()
    if args.limit:
        apps = apps[: args.limit]
    print(f"{len(apps)} ready applications in catalog", flush=True)
    if not apps:
        return 1

    counts = {"fetched": 0, "cached": 0, "no-build": 0, "no-version": 0}
    done = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for result in pool.map(lambda a: fetch_one(args.corpus_root, a), apps):
            counts[result] += 1
            done += 1
            if done % 100 == 0:
                print(f"  {done}/{len(apps)}: {counts}", flush=True)
    print(f"done: {counts}", flush=True)
    fap_count = sum(1 for _ in args.corpus_root.rglob("*.fap"))
    print(f"corpus: {fap_count} fap files under {args.corpus_root}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
