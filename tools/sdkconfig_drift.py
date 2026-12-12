#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Does sdkconfig.defaults say what the board revisions build with?

Every build names a checked-in sdkconfig.v1 / sdkconfig.v2, and Kconfig loads
sdkconfig.defaults (then sdkconfig.defaults.<target>) first and that file on
top: for a key the revision file holds, the revision file decides and the line
in sdkconfig.defaults does nothing. A line there that says something else is a
comment that lies -- CONFIG_ESP_TASK_WDT_PANIC=y sat in sdkconfig.defaults
under "task-WDT leaves a core dump" while no revision built with it (audit
2026-12-09). This lists every key set in the defaults files whose value differs
in a revision's sdkconfig, or that the revision's sdkconfig does not have at
all (no such option for that chip, or the file predates it).

A difference that is meant goes in config/sdkconfig_drift_allow.json with its
reason; an entry there that no longer matches a difference is reported too, so
the list cannot outlive what it excuses.

  sdkconfig_drift.py [--root DIR] [--allow FILE]

Exit 0 nothing outside the allow-list, 1 a difference or a stale allow entry,
2 a file is missing or cannot be parsed.
"""

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ALLOW = "config/sdkconfig_drift_allow.json"
SET = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$")
UNSET = re.compile(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$")
REV_FILE = re.compile(r"^sdkconfig\.(v[0-9]+)$")
NOT_SET = "not set"   # "# CONFIG_X is not set" and CONFIG_X=n
ABSENT = "absent"     # the file has no line for the key


class BadInput(Exception):
    pass


def norm(value):
    """One spelling per value: =n is 'not set', hex compares without case."""
    value = value.strip()
    if value == "n":
        return NOT_SET
    if re.fullmatch(r"0[xX][0-9a-fA-F]+", value):
        return value.lower()
    return value


def parse(path):
    """{key: (value, line number)}; the last line for a key is the one Kconfig keeps."""
    try:
        text = Path(path).read_text(encoding="utf-8")
    except OSError as e:
        raise BadInput(f"{path}: {e.strerror}") from e
    out = {}
    for n, line in enumerate(text.splitlines(), 1):
        line = line.rstrip()
        m = SET.match(line)
        if m:
            out[m[1]] = (norm(m[2]), n)
            continue
        m = UNSET.match(line)
        if m:
            out[m[1]] = (NOT_SET, n)
    return out


def revisions(root):
    """[(rev, path)] for every sdkconfig.v<N> in the project, v1 before v2 before v10."""
    found = []
    for p in Path(root).iterdir():
        m = REV_FILE.match(p.name)
        if m and p.is_file():
            found.append((m[1], p))
    return sorted(found, key=lambda rp: int(rp[0][1:]))


def defaults_for(root, rev_cfg):
    """{key: (value, 'file:line')} as Kconfig sees the defaults for this revision's target: sdkconfig.defaults,
    then sdkconfig.defaults.<target> over it."""
    root = Path(root)
    names = ["sdkconfig.defaults"]
    target = rev_cfg.get("CONFIG_IDF_TARGET")
    if target and (root / f"sdkconfig.defaults.{target[0].strip(chr(34))}").is_file():
        names.append(f"sdkconfig.defaults.{target[0].strip(chr(34))}")
    merged = {}
    for name in names:
        for key, (value, line) in parse(root / name).items():
            merged[key] = (value, f"{name}:{line}")
    return merged


def differences(root):
    """Every key the defaults set that a revision's sdkconfig has differently, or not at all."""
    revs = revisions(root)
    if not revs:
        raise BadInput(f"{root}: no sdkconfig.v<N> file")
    out = []
    for rev, path in revs:
        cfg = parse(path)
        for key, (want, where) in defaults_for(root, cfg).items():
            have = cfg[key][0] if key in cfg else ABSENT
            # An option the build does not have is off: "not set" in the defaults says the same.
            if have == want or (have == ABSENT and want == NOT_SET):
                continue
            out.append({"rev": rev, "file": path.name, "key": key, "defaults": want, "sdkconfig": have,
                        "where": where})
    return out


def load_allow(path):
    """[{key, rev, defaults, sdkconfig, why}]; a missing file allows nothing."""
    path = Path(path)
    if not path.exists():
        return []
    try:
        doc = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise BadInput(f"{path}: {e}") from e
    entries = doc.get("allow") if isinstance(doc, dict) else None
    if not isinstance(entries, list):
        raise BadInput(f'{path}: expected {{"allow": [...]}}')
    seen = set()
    for i, e in enumerate(entries):
        if not isinstance(e, dict):
            raise BadInput(f"{path}: allow[{i}] is not an object")
        for field in ("key", "rev", "defaults", "sdkconfig", "why"):
            if not isinstance(e.get(field), str) or not e[field].strip():
                raise BadInput(f"{path}: allow[{i}] needs a non-empty \"{field}\"")
        if (e["key"], e["rev"]) in seen:
            raise BadInput(f"{path}: {e['key']} {e['rev']} is listed twice")
        seen.add((e["key"], e["rev"]))
    return entries


def judge(diffs, allow):
    """(open, allowed, stale): differences nobody excused, the excused ones as (difference, why), and allow
    entries that match no difference as it stands now."""
    by_id = {(e["key"], e["rev"]): e for e in allow}
    used = set()
    opened, allowed = [], []
    for d in diffs:
        e = by_id.get((d["key"], d["rev"]))
        if e and norm(e["defaults"]) == d["defaults"] and norm(e["sdkconfig"]) == d["sdkconfig"]:
            allowed.append((d, e["why"]))
            used.add((d["key"], d["rev"]))
        else:
            opened.append(d)
    stale = [e for e in allow if (e["key"], e["rev"]) not in used]
    return opened, allowed, stale


def describe(d):
    have = "is not in the file" if d["sdkconfig"] == ABSENT else f"is {d['sdkconfig']}"
    return f"{d['file']}: {d['key']} {have}, {d['where']} says {d['defaults']}"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--root", default=str(ROOT), help="project directory (default: this repository)")
    ap.add_argument("--allow", help=f"allow-list (default: <root>/{ALLOW})")
    args = ap.parse_args(argv)
    allow_path = Path(args.allow) if args.allow else Path(args.root) / ALLOW
    try:
        opened, allowed, stale = judge(differences(args.root), load_allow(allow_path))
    except BadInput as e:
        print(f"sdkconfig_drift: {e}", file=sys.stderr)
        return 2

    for d, why in allowed:
        print(f"allowed  {describe(d)} -- {why}")
    for d in opened:
        print(f"DIFFERS  {describe(d)}")
    for e in stale:
        print(f"STALE    {allow_path.name}: {e['key']} {e['rev']} (defaults {e['defaults']}, sdkconfig "
              f"{e['sdkconfig']}) matches no difference any more")
    if opened:
        print(f"\n{len(opened)} key(s) in sdkconfig.defaults say something the revision does not build with. "
              "The revision's sdkconfig.v* is what the build uses: make both files say the value that is meant "
              f"(and reconfigure, so Kconfig rewrites sdkconfig.v*), or add the key to {ALLOW} with the reason.")
    if stale:
        print(f"\n{len(stale)} entr{'y' if len(stale) == 1 else 'ies'} in {ALLOW} excuse nothing: delete "
              "them, or correct their values to the difference that is there now.")
    if not opened and not stale:
        print(f"sdkconfig.defaults agrees with every sdkconfig.v* ({len(allowed)} deliberate difference(s) allowed)")
    return 1 if opened or stale else 0


if __name__ == "__main__":
    sys.exit(main())
