#!/usr/bin/env python3
"""The PSRAM pages a built image takes, against config/image_budget.json.

  check_image_budget.py --rev v2 --kit full [--elf build_v2/CrossPad.elf]
                        [--budget config/image_budget.json] [--summary FILE]

At boot the image's code and constants are copied into PSRAM in 64 kB pages
(SPIRAM_FETCH_INSTRUCTIONS + SPIRAM_RODATA; the linker reserves them as
.ext_ram.dummy), so a page the image grows is 64 kB the UI loses, with no
error anywhere. The page count rises in two ways: .flash.text crosses its page
boundary (every constant then moves a page up), or the constants cross theirs.

Prints the page count and how many bytes each of the two is from its boundary.
--summary appends the same as Markdown (the job summary in CI).

Exit 1 when the kit has a baseline in the budget file and the image needs more
pages than it; 2 when that kit's ELF cannot be read; 0 otherwise. A kit the
file does not list is reported and never fails, whatever its size.

The ELF section headers are read here, not through xtensa-esp32s3-elf-size:
the numbers are the ones `size -A` prints, and the host tests need no toolchain.
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import sys
from pathlib import Path
from typing import NamedTuple

REPO = Path(__file__).resolve().parent.parent
BUDGET = REPO / "config" / "image_budget.json"

SHT_NOBITS = 8
SHF_ALLOC = 0x2
TEXT = ".flash.text"
RESERVED = ".ext_ram.dummy"


class Section(NamedTuple):
    name: str
    type: int
    flags: int
    addr: int
    size: int

    @property
    def end(self) -> int:
        return self.addr + self.size


class Report(NamedTuple):
    pages: int
    text_pages: int
    reserved_bytes: int
    text_bytes: int
    data_bytes: int
    text_headroom: int
    data_headroom: int


def read_sections(elf: Path) -> list[Section]:
    """The section headers of a 32-bit little-endian ELF (what the S3 links)."""
    blob = elf.read_bytes()
    if blob[:6] != b"\x7fELF\x01\x01":
        raise ValueError("not a 32-bit little-endian ELF")
    try:
        shoff, = struct.unpack_from("<I", blob, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", blob, 0x2E)
        raw = [struct.unpack_from("<6I", blob, shoff + i * shentsize) for i in range(shnum)]
        names_at = raw[shstrndx][4]
        out = []
        for name_off, sh_type, flags, addr, _off, size in raw:
            start = names_at + name_off
            out.append(Section(blob[start:blob.index(b"\0", start)].decode(), sh_type, flags, addr, size))
        return out
    except (struct.error, IndexError, ValueError) as e:
        raise ValueError(f"damaged section table ({e})") from e


def measure(sections: list[Section], page: int) -> Report:
    by_name = {s.name: s for s in sections}
    missing = [n for n in (RESERVED, TEXT) if n not in by_name]
    if missing:
        raise ValueError(f"no {' / '.join(missing)} section (an image built without SPIRAM_FETCH_INSTRUCTIONS + SPIRAM_RODATA?)")
    reserved, text = by_name[RESERVED], by_name[TEXT]

    def pages_of(s: Section) -> int:
        return -(-(s.addr % page + s.size) // page)

    def to_boundary(end: int) -> int:
        return -end % page

    # What is copied behind the code: the loaded sections inside the reserved
    # range (.flash.appdesc, .flash.rodata, ...). The NOBITS ones there are the
    # placeholders themselves and .flash.rodata_noload, which stays in flash.
    data = [s for s in sections
            if s.flags & SHF_ALLOC and s.type != SHT_NOBITS and s.size
            and reserved.addr <= s.addr < reserved.end]
    if not data:
        raise ValueError(f"no loaded section inside {RESERVED}")
    data_end = max(s.end for s in data)
    return Report(pages=pages_of(reserved), text_pages=pages_of(text), reserved_bytes=reserved.size,
                  text_bytes=text.size, data_bytes=sum(s.size for s in data),
                  text_headroom=to_boundary(text.end), data_headroom=to_boundary(data_end))


def baseline_for(budget: dict, rev: str, kit: str) -> dict | None:
    return budget.get("baseline", {}).get(rev, {}).get(kit)


def lines_for(r: Report, rev: str, kit: str, baseline: dict | None, page: int) -> tuple[list[str], bool]:
    kb = page // 1024
    allowed = baseline["pages"] if baseline else None
    over = allowed is not None and r.pages > allowed
    head = f"PSRAM image pages (rev {rev}, kit {kit}): {r.pages}"
    head += f", baseline {allowed}" if baseline else ", no baseline for this kit (reported only)"
    lines = [
        head,
        f"  {r.text_pages} code + {r.pages - r.text_pages} constants, {kb} kB each ({RESERVED} {r.reserved_bytes} B)",
        f"  code      {r.text_bytes:>9d} B, {r.text_headroom:>6d} B to its next page",
        f"  constants {r.data_bytes:>9d} B, {r.data_headroom:>6d} B to its next page",
        f"  headroom to the next page: {min(r.text_headroom, r.data_headroom)} B",
    ]
    if over:
        extra = r.pages - allowed
        lines.append(f"OVER THE BASELINE by {extra} page{'s' if extra > 1 else ''}: {extra * kb} kB of PSRAM the UI loses. "
                     f"Shrink the image, or raise baseline.{rev}.{kit}.pages in config/image_budget.json "
                     "in this pull request and give the reason there.")
        lines.append(f"  one page back: {page - r.text_headroom} B less code, or {page - r.data_headroom} B less constants")
    elif baseline and r.pages < allowed:
        lines.append(f"  under the baseline by {allowed - r.pages}: lower baseline.{rev}.{kit}.pages "
                     "in config/image_budget.json to keep the gain")
    return lines, over


def write_summary(path: Path, rev: str, kit: str, lines: list[str]) -> None:
    with path.open("a") as f:
        f.write(f"### rev {rev}, kit {kit} — PSRAM pages of the image\n```\n" + "\n".join(lines) + "\n```\n")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rev", required=True, help="board revision, e.g. v2")
    ap.add_argument("--kit", required=True, help="firmware kit id, e.g. full")
    ap.add_argument("--elf", type=Path, help="default build_<rev>/CrossPad.elf")
    ap.add_argument("--budget", type=Path, default=BUDGET)
    ap.add_argument("--summary", type=Path, help="append the report as Markdown to this file")
    args = ap.parse_args(argv)

    budget = json.loads(args.budget.read_text())
    page = budget["page_bytes"]
    baseline = baseline_for(budget, args.rev, args.kit)
    elf = args.elf or REPO / f"build_{args.rev}" / "CrossPad.elf"
    annotate = os.environ.get("GITHUB_ACTIONS") == "true"
    try:
        report = measure(read_sections(elf), page)
    except (OSError, ValueError) as e:
        lines = [f"PSRAM image pages (rev {args.rev}, kit {args.kit}): cannot read {elf}: {e}"]
        print(lines[0])
        if args.summary:
            write_summary(args.summary, args.rev, args.kit, lines)
        if baseline and annotate:
            print(f"::error title=PSRAM pages::{lines[0]}")
        return 2 if baseline else 0

    lines, over = lines_for(report, args.rev, args.kit, baseline, page)
    print("\n".join(lines))
    if args.summary:
        write_summary(args.summary, args.rev, args.kit, lines)
    if over and annotate:
        print(f"::error title=PSRAM pages::rev {args.rev}, kit {args.kit}: {report.pages} pages, "
              f"baseline {baseline['pages']} (config/image_budget.json)")
    return 1 if over else 0


if __name__ == "__main__":
    sys.exit(main())
