#!/usr/bin/env python3
"""A playing scene halved with the playhead past its new end: no burst of notes.

Up to crosspad-core 2.51.0 the poll after `SEQ HALF` could fire every note of
the shortened pattern at once (the clock still read the old position while
the sequencer's window was back at zero): about one press in three.

Uses the scene that is current: `SEQ DOUBLE` until it is 8 bars, `SEQ PLAY`,
then per round waits for the playhead to be in the second half, sends
`SEQ HALF` and reads `PAD_STATS` right after it (one open port, a few ms
apart), and doubles it back. A burst is `played=` rising by a quarter of the
notes or more inside those few ms; a clean halve is +0 (+1 when a note falls
on that instant). The position `SEQ HALF` answers with must be inside the
loop, on the same beat the playhead was on (2 * pos - 1). At the end the
scene is halved back to what it was and `SEQ_DUMP` is compared with the start.

  exit 0  no burst, every position inside the loop
  exit 1  a burst, or a position outside the loop (the firmware)
  exit 2  the scene cannot be used, or no CDC (the bench)

  python3 tools/hil_seq_halve_playing.py            # 12 rounds
  python3 tools/hil_seq_halve_playing.py --rounds 24

The pattern sounds while it runs: set the speakers first (`OUTVOL 2 5`).
Needs pyserial and the bench lease ($CROSSPAD_BENCH_HOLDER) like every tool.
"""
from __future__ import annotations

import argparse
import glob
import random
import re
import sys
import time

import serial


def port() -> str:
    found = sorted(glob.glob("/dev/serial/by-id/usb-TinyUSB_Crosspad_*-if00")
                   or glob.glob("/dev/cu.usbmodem1*"))
    if not found:
        print("no CrossPad CDC port")
        sys.exit(2)
    return found[0]


def ask(s: serial.Serial, verb: str, want: str, secs: float = 2.0) -> str:
    """Everything the board answered to @p verb, read until a line with @p want ends."""
    s.reset_input_buffer()
    s.write((verb + "\r\n").encode())
    buf = b""
    end = time.time() + secs
    while time.time() < end:
        buf += s.read(4096)
        if want.encode() in buf and buf.endswith(b"\n"):
            break
    return buf.decode(errors="replace")


def seq(s: serial.Serial, arg: str = "") -> dict:
    out = ask(s, ("SEQ " + arg).strip(), "SEQ:")
    m = re.search(r"state=(\d+).*scene=(\d+)>.*bars=([\d/]+) ev=([\d/]+).*pos=([\d.]+)", out)
    if not m:
        print("no SEQ reply:", out[:200])
        sys.exit(2)
    sc = int(m.group(2))
    return dict(state=int(m.group(1)), bars=int(m.group(3).split("/")[sc]),
                ev=int(m.group(4).split("/")[sc]), pos=float(m.group(5)),
                raw=out.strip().splitlines()[-1])


def played(s: serial.Serial) -> int:
    out = ask(s, "PAD_STATS", "PADSTATS:")
    m = re.search(r"played=(\d+)", out)
    if not m:
        print("no PAD_STATS reply:", out[:200])
        sys.exit(2)
    return int(m.group(1))


def dump(s: serial.Serial) -> list[str]:
    out = ask(s, "SEQ_DUMP", "SEQDUMP:", 3.0)
    time.sleep(0.2)
    out += s.read(65536).decode(errors="replace")
    return sorted(l.strip() for l in out.splitlines() if l.startswith("SEQDUMP: seq="))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rounds", type=int, default=12)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    rnd = random.Random(a.seed)

    s = serial.Serial(port(), 115200, timeout=0.02)
    print("firmware:", ask(s, "APP_SHA", "APPSHA:").strip().splitlines()[-1])
    s0 = seq(s)
    d0 = dump(s)
    print("start:", s0["raw"][:170])
    if s0["state"] != 0 or s0["ev"] < 2 or s0["bars"] not in (1, 2, 4):
        print("scene not usable: needs a stopped scene of 1, 2 or 4 bars with notes")
        return 2

    doubles = 0
    cur = s0
    while cur["bars"] < 8:
        cur = seq(s, "DOUBLE")
        doubles += 1
        if doubles > 3:
            print("DOUBLE refused:", cur["raw"][:120])
            return 2
    notes = cur["ev"]
    print(f"playing {cur['bars']} bars / {notes} notes, {a.rounds} rounds")

    bad = 0
    seq(s, "PLAY")
    try:
        for r in range(a.rounds):
            target = rnd.uniform(0.53, 0.95)
            end = time.time() + 40
            while time.time() < end:
                before = seq(s)
                if target <= before["pos"] < 0.97:
                    break
                time.sleep(0.01)
            p0 = played(s)
            before = seq(s)
            t0 = time.time()
            after = seq(s, "HALF")
            p1 = played(s)
            ms = (time.time() - t0) * 1000
            want = before["pos"] * 2 - 1
            burst = p1 - p0 >= max(2, notes // 4)
            outside = after["pos"] >= 1.0
            off = abs(after["pos"] - want) > 0.02
            verdict = "BURST" if burst else "outside the loop" if outside else "off the beat" if off else "ok"
            bad += burst or outside or off
            print(f"round {r + 1:2}: HALF at pos {before['pos']:.3f} of 8 bars -> played +{p1 - p0} in {ms:.0f} ms, "
                  f"pos {after['pos']:.3f} of {after['bars']} bars (same beat = {want:.3f}): {verdict}")
            time.sleep(0.4)
            back = seq(s, "DOUBLE")
            if back["bars"] != 8:
                print("DOUBLE back refused:", back["raw"][:120])
                return 2
    finally:
        seq(s, "STOP")
        time.sleep(0.2)
        cur = seq(s)
        while cur["bars"] > s0["bars"]:
            cur = seq(s, "HALF")
        time.sleep(0.3)

    cur = seq(s)
    d1 = dump(s)
    same = d0 == d1 and cur["bars"] == s0["bars"] and cur["ev"] == s0["ev"]
    print("end:", cur["raw"][:170])
    print(f"scene as at the start: {same} (bars {s0['bars']}->{cur['bars']}, notes {s0['ev']}->{cur['ev']})")
    print(f"{a.rounds - bad} of {a.rounds} rounds clean")
    return 1 if bad else 0 if same else 2


if __name__ == "__main__":
    sys.exit(main())
