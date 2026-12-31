#!/usr/bin/env python3
"""Check the words the user manual quotes from the screen against the code.

docs/manual marks every word that appears on the device with
<span class="lbl">. Nothing compared those words with the firmware, and the
manual went on naming a Firmware tab (Library) two releases after the tab was
removed. This reads every string literal of the firmware's own sources (main/
and the components/ submodules, tests and #include lines left out) and fails
on a label that is none of them.

A label passes when

- it is a string literal, or a run of whole words inside one
  ("Install and run", "SD card as USB drive"); or
- it holds a part the screen fills in or draws -- a number, the placeholders
  n / m / "…" / <name>, an arrow or another glyph, a "/" between two states --
  and every fixed run of words between those parts is found the same way
  ("LOADING n%" needs "LOADING", "◀ ARR" needs "ARR"; a printf conversion in
  the code counts as such a part, so "2b" is found in "%ub"); or
- it is put together from several strings and each of its words is one whole
  string in the code (a CDC verb with its argument: "MIDI_CC" and "GIVE"); or
- it has no letter at all (an arrow, a minus): there is nothing to look up; or
- it is listed in docs/manual/labels-not-in-code.txt with the reason: names
  that are not firmware text (a DAW's folders, a file-name pattern).

Matching is case-sensitive: the manual quotes the screen as it is drawn.
Labels the firmware upper-cases while drawing belong in the list above.

Usage: python3 tools/manual_labels.py [--root DIR] [-v]
Exit 0 = every label is in the code, 1 = some are not, 2 = nothing to compare
(a submodule is not checked out, or the manual has no labels).
"""
from __future__ import annotations

import argparse
import html
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CHAPTERS = "docs/manual/chapters"
ALLOWED = "docs/manual/labels-not-in-code.txt"
SOURCE_DIRS = ("main", "components")
SOURCE_SUFFIXES = {".c", ".cpp", ".cc", ".h", ".hpp", ".inc"}
SKIP_PARTS = {"tests", "test", "host_test", "managed_components", "build", "third_party", "docs"}
# Submodules the manual quotes most; an empty one means "not checked out",
# and every label of that app would fail for the wrong reason.
NEEDED = ("components/crosspad-gui/src", "components/crosspad-core/include",
          "components/crosspad-sampler/src")

LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
LABEL = re.compile(r'<span class="lbl">(.*?)</span>', re.S)
TAG = re.compile(r"<[^>]+>")
WORD = r"[A-Za-z0-9_+#']"
# What the screen fills in or draws: the manual's placeholders and glyphs.
VARIABLE = re.compile(
    r"<[^<>]*>"                    # <nazwa>, <ms>
    r"|…|\.\.\."                   # elided text
    r"|(?<![A-Za-z0-9_])[nm](?![A-Za-z0-9_])"   # n, m, n/m
    r"|[^\x00-\x7f]"               # arrows, ticks, the minus sign, dashes
    r"|[%/=:]"                     # n%, ON/OFF, key=, a reply's "NAME:"
)
LETTER = re.compile(r"[A-Za-z]")
PRINTF = re.compile(r"%[-+ #0-9.*]*(?:hh|h|ll|l|z|j|t)?[a-zA-Z]")
ESCAPES = {"n": "\n", "t": "\t", '"': '"', "\\": "\\", "'": "'"}


def unescape(lit: str) -> str:
    return re.sub(r"\\(.)", lambda m: ESCAPES.get(m.group(1), m.group(1)), lit)


def literals_of(text: str) -> set[str]:
    out: set[str] = set()
    for line in text.splitlines():
        if line.lstrip().startswith("#") and "include" in line.split('"', 1)[0]:
            continue
        for m in LITERAL.finditer(line):
            if m.group(1):
                out.add(unescape(m.group(1)))
    return out


def source_literals(root: Path) -> set[str]:
    out: set[str] = set()
    for d in SOURCE_DIRS:
        for f in (root / d).rglob("*"):
            if f.suffix not in SOURCE_SUFFIXES or not f.is_file():
                continue
            if SKIP_PARTS & set(f.relative_to(root).parts):
                continue
            out |= literals_of(f.read_text(encoding="utf-8", errors="replace"))
    return out


def labels_of(page: str) -> list[tuple[int, str]]:
    """(line, label) for every lbl span, tags inside it dropped."""
    out = []
    for m in LABEL.finditer(page):
        text = html.unescape(TAG.sub("", m.group(1)))
        out.append((page.count("\n", 0, m.start()) + 1, " ".join(text.split())))
    return out


def manual_labels(root: Path) -> dict[str, list[str]]:
    found: dict[str, list[str]] = {}
    base = root / CHAPTERS
    for f in sorted(base.rglob("*.html")):
        for line, label in labels_of(f.read_text(encoding="utf-8")):
            if label:
                found.setdefault(label, []).append(f"{f.relative_to(root).as_posix()}:{line}")
    return found


def allowed_labels(root: Path) -> dict[str, str]:
    """label -> reason, from lines "label<TAB or two spaces># reason"."""
    out: dict[str, str] = {}
    path = root / ALLOWED
    if not path.is_file():
        return out
    for raw in path.read_text(encoding="utf-8").splitlines():
        if not raw.strip() or raw.lstrip().startswith("#"):
            continue
        label, _, reason = raw.partition("  # ")
        out[label.strip()] = reason.strip()
    return out


class Corpus:
    def __init__(self, literals: set[str]):
        self.literals = literals
        # A conversion is where the screen puts a value: "%ub" reads " b".
        plain = {PRINTF.sub(" ", l) for l in literals}
        self.blob = "\n".join(sorted(literals | plain))

    def has_phrase(self, phrase: str) -> bool:
        """The words of `phrase`, in a row and whole, inside one string."""
        phrase = " ".join(w for w in phrase.strip().strip("/").split() if LETTER.search(w))
        if not phrase:
            return True
        if phrase in self.literals:
            return True
        pat = re.escape(phrase).replace(r"\ ", r"[^A-Za-z0-9\n]+")
        return re.search(rf"(?<!{WORD}){pat}(?!{WORD})", self.blob) is not None

    def has_words(self, run: str) -> bool:
        """Every word of `run` is a whole string of its own."""
        words = [w for w in run.split() if LETTER.search(w)]
        return len(words) > 1 and all(w in self.literals for w in words)

    def how(self, label: str) -> str | None:
        """How the label is found in the code, None when it is not."""
        if label in self.literals:
            return "literal"
        if not LETTER.search(label):
            return "glyph"
        if self.has_phrase(label):
            return "phrase"
        if self.has_words(label):
            return "words"
        runs = [r for r in VARIABLE.split(label) if LETTER.search(r)]
        for run in runs:
            if self.has_phrase(run) or self.has_words(run):
                continue
            parts = [p for p in re.split(r"\d+", run) if LETTER.search(p)]
            if parts == [run] or not all(self.has_phrase(p) for p in parts):
                return None
        return "parts" if runs else "glyph"


def check(labels: dict[str, list[str]], literals: set[str],
          allowed: dict[str, str]) -> tuple[list[str], list[str]]:
    """(labels missing from the code, allow-list entries nothing uses)."""
    corpus = Corpus(literals)
    missing = [l for l in labels if l not in allowed and corpus.how(l) is None]
    unused = [l for l in allowed if l not in labels]
    return missing, unused


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", type=Path, default=ROOT, help="platform-idf checkout")
    ap.add_argument("-v", "--verbose", action="store_true", help="list every label and how it passed")
    args = ap.parse_args(argv)
    root = args.root.resolve()

    for rel in NEEDED:
        d = root / rel
        if not d.is_dir() or not any(d.iterdir()):
            print(f"manual_labels: {rel} is empty -- run "
                  "`git submodule update --init components`", file=sys.stderr)
            return 2
    labels = manual_labels(root)
    if not labels:
        print(f"manual_labels: no class=\"lbl\" spans under {CHAPTERS}", file=sys.stderr)
        return 2
    literals = source_literals(root)
    allowed = allowed_labels(root)
    missing, unused = check(labels, literals, allowed)

    if args.verbose:
        corpus = Corpus(literals)
        for label in sorted(labels):
            print(f"{'listed' if label in allowed else corpus.how(label) or 'MISSING':8} {label}")
    for label in missing:
        print(f"{labels[label][0]}: \"{label}\" is not a string in the code"
              + (f" (+{len(labels[label]) - 1} more)" if len(labels[label]) > 1 else ""))
    for label in unused:
        print(f"{ALLOWED}: \"{label}\" is not used in the manual any more: remove the line")
    uses = sum(len(v) for v in labels.values())
    print(f"manual_labels: {len(labels)} labels ({uses} uses), {len(literals)} strings in the code, "
          f"{len(allowed)} listed, {len(missing)} missing")
    return 1 if missing or unused else 0


if __name__ == "__main__":
    sys.exit(main())
