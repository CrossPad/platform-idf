#!/usr/bin/env python3
"""The on-device Help page as one kit's image shows it.

main/docs/instructions.md is one page for every kit. A mark says what a part
of it needs, and main/collect_assets.cmake stages the page through this tool
with what the kit being built has:

    <!-- kit: sampler -->          alone on the line above a "## " heading:
    ## Kits                        the whole section needs the Sampler

    - 11 Mixer: ... <!-- kit: mixer -->      at the end of a line: that line

A mark lists tags separated by spaces; all of them must hold, "!tag" holds
when the kit lacks it. Tags: the id of a registered app (a
components/crosspad-<id> the kit registers, a main/app/<id>), "sample-engine",
and "home-pads" / "home-grid" / "home-list" for the kit's home screen. The
marks never reach the board; crosspad-gui's markdown view skips them where the
page is shown as it is (the simulator).

    help_for_kit.py main/docs/instructions.md out.md --has sampler mixer home-pads
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

MARK = re.compile(r"\s*<!--\s*kit:\s*([^>]*?)\s*-->\s*$")


class MarkError(Exception):
    """A mark the page cannot be filtered by."""


def _holds(tags: str, has: set[str]) -> bool:
    return all((t[1:] not in has) if t.startswith("!") else (t in has) for t in tags.split())


def filter_help(md: str, has: set[str]) -> str:
    """Return `md` without the parts whose marks `has` does not satisfy, and without the marks."""
    out: list[str] = []
    keep_section = True
    pending: str | None = None          # a mark waiting for its heading
    for n, line in enumerate(md.splitlines(), 1):
        m = MARK.search(line)
        text = line[:m.start()] if m else line
        if pending is not None:
            if not line.startswith("## "):
                raise MarkError(f"line {n - 1}: a mark alone on a line must stand above a '## ' heading")
            keep_section = _holds(pending, has)
            pending = None
        elif line.startswith("## "):
            keep_section = True
        if m and not text:
            pending = m.group(1)
            continue
        if "<!--" in text:
            raise MarkError(f"line {n}: a comment that is not a '<!-- kit: ... -->' mark at the end of the line")
        if keep_section and (not m or _holds(m.group(1), has)):
            out.append(text)
    if pending is not None:
        raise MarkError("the page ends with a mark that has no heading")
    # A dropped section or line leaves its blank lines behind: one at most between parts.
    page = re.sub(r"\n{3,}", "\n\n", "\n".join(out)).strip("\n")
    return page + "\n"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("page", type=Path, help="the page with marks (main/docs/instructions.md)")
    ap.add_argument("out", type=Path, help="where the kit's page goes")
    ap.add_argument("--has", nargs="*", default=[], help="what the kit has: app ids and feature tags")
    args = ap.parse_args(argv)
    try:
        page = filter_help(args.page.read_text(encoding="utf-8"), set(args.has))
    except MarkError as e:
        print(f"{args.page}: {e}", file=sys.stderr)
        return 1
    # Bytes, not text: text mode writes CRLF on Windows, and the assets id is a hash of this file.
    args.out.write_bytes(page.encode("utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
