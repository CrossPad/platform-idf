#!/usr/bin/env python3
"""After publishing: crosspad.app's device catalog lists the tag for every kit
built, still lists the newest stable (the Worker reads only the newest 20
releases; retention keeps the stable inside that window, this proves it), and
puts every kit on the Store shelf its profile names (a Worker that does not
pass "category" leaves every kit on Music).

  catalog_check.py --repo R --tag T --matrix JSON [--timeout 900] [--interval 15]
"""
import argparse
import json
import sys
import time
import urllib.request
from pathlib import Path

import ci_alert
import fw_semver
import gh_api

CATALOG = "https://crosspad.app/api/device/catalog?rev={rev}"


PROFILE_DIR = Path(__file__).resolve().parent.parent / "config" / "profiles"
# What a board does with a kit the catalog gives no category (core FwCategory).
DEFAULT_SHELF = "music"


def cells(matrix_json: str) -> list[tuple[str, str]]:
    return [(c["rev"], c["kit"]) for c in json.loads(matrix_json)["include"]]


def shelves(matrix_json: str, profile_dir: Path = PROFILE_DIR) -> dict[str, str]:
    """Kit -> the shelf its profile names, for the kits the matrix built."""
    out = {}
    for c in json.loads(matrix_json)["include"]:
        prof = json.loads((profile_dir / f"{c['profile']}.json").read_text())
        out[c["kit"]] = prof.get("category", DEFAULT_SHELF)
    return out


def listed(catalog: dict, kit: str) -> set[str]:
    for k in catalog.get("kits", []):
        if k.get("kit") == kit:
            return {v.get("tag") for v in k.get("versions", [])}
    return set()


def missing(catalogs: dict, tag: str, cell_list, stable: str | None) -> list[str]:
    problems = []
    for rev, kit in cell_list:
        if tag not in listed(catalogs.get(rev, {}), kit):
            problems.append(f"{rev}/{kit}: {tag} not listed")
    if stable:
        for rev in sorted({r for r, _ in cell_list}):
            if stable not in listed(catalogs.get(rev, {}), "full"):
                problems.append(f"{rev}/full: newest stable {stable} not listed")
    return problems


def wrong_shelf(catalogs: dict, cell_list, want: dict[str, str]) -> list[str]:
    problems = []
    for rev, kit in cell_list:
        entry = next((k for k in catalogs.get(rev, {}).get("kits", []) if k.get("kit") == kit), {})
        have = entry.get("category", DEFAULT_SHELF)
        if kit in want and have != want[kit]:
            problems.append(f"{rev}/{kit}: on the {have} shelf, its profile says {want[kit]}")
    if problems:
        problems.append("the catalog's category comes from crosspad.app's crosspad-device Worker: deploy it")
    return problems


def newest_published_stable(releases) -> str | None:
    stables = [t for t in (fw_semver.parse(r.get("tag_name", "")) for r in releases
                           if not r.get("draft")) if t is not None and t.stable]
    return max(stables, key=fw_semver.key).name if stables else None


def fetch(rev: str) -> dict:
    # A public endpoint, so no GitHub token: gh_api is for api.github.com only.
    req = urllib.request.Request(CATALOG.format(rev=rev), headers={"User-Agent": "crosspad-ci"})
    with urllib.request.urlopen(req, timeout=20) as r:
        body = json.loads(r.read())
    if not isinstance(body, dict):
        raise ValueError(f"catalog for {rev} is not a JSON object")
    return body


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--repo", required=True)
    ap.add_argument("--tag", required=True)
    ap.add_argument("--matrix", required=True)
    ap.add_argument("--timeout", type=float, default=900)
    ap.add_argument("--interval", type=float, default=15)
    ns = ap.parse_args(argv)
    try:
        stable = newest_published_stable(gh_api.from_env().paginate(f"/repos/{ns.repo}/releases"))
    except Exception as e:
        msg = f"release listing failed: {type(e).__name__}"
        ci_alert.send(f"catalog: {ns.tag}", msg)
        print(f"::error::{msg}")
        return 1
    cell_list = cells(ns.matrix)
    want = shelves(ns.matrix)
    deadline = time.monotonic() + ns.timeout
    while True:
        try:
            cats = {rev: fetch(rev) for rev in sorted({r for r, _ in cell_list})}
            problems = missing(cats, ns.tag, cell_list, stable)
            # A catalog that lists the tag was built from its kits.json: waiting moves no kit.
            final = not problems
            problems = problems or wrong_shelf(cats, cell_list, want)
        except Exception as e:  # null kits (TypeError), IncompleteRead, ...: retry, then alert
            what = str(e) if isinstance(e, (OSError, ValueError)) else f"{type(e).__name__}: {e}"
            problems, final = [f"catalog fetch failed: {what}"], False
        if not problems:
            print(f"catalog lists {ns.tag} for {len(cell_list)} cell(s), each on its shelf; "
                  f"newest stable: {stable or 'none'}")
            return 0
        if final or time.monotonic() >= deadline:
            break
        time.sleep(max(0.0, min(ns.interval, deadline - time.monotonic())))
    ci_alert.send(f"catalog: {ns.tag}", "\n".join(problems))
    for p in problems:
        print(f"::error::{p}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
