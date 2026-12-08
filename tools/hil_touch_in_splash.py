#!/usr/bin/env python3
"""A finger on the screen while the boot splash plays: the board must boot on.

The touch callbacks are attached in setupLVGL(), the gui platform is installed
only after the splash (up to 6 s later). Up to v1.1.5 a press in between
asserted in getGuiPlatform() on the LVGL task: a panic, a reboot, and on the
first boot after an update a rollback.

The board is reset through the STM bridge (crosspad-hil console --reset) and
the contact is injected over CDC (TOUCH_TAP / TOUCH_DRAG) as soon as the port
is back: the reset command itself returns ~9 s after boot, long after the
splash, so the port is watched from here. The contact counts only when the
board says the screen is not up yet (UI_TREE answers not_ready right after
it), or when it panics.

  exit 0  the contact landed in the splash and the board booted on
  exit 1  the board panicked (RESET_LOG has a new PANIC)
  exit 2  the contact never landed in the splash (setup: retry, or no CDC)

  python3 tools/hil_touch_in_splash.py                  # a tap
  python3 tools/hil_touch_in_splash.py --gesture swipe  # a back swipe
  python3 tools/hil_touch_in_splash.py --rounds 3

Needs pyserial and the bench lease ($CROSSPAD_BENCH_HOLDER) like every tool.
"""
from __future__ import annotations

import argparse
import glob
import os
import re
import subprocess
import sys
import time

import serial

HERE = os.path.dirname(os.path.abspath(__file__))
GESTURES = {
    "tap":   "TOUCH_TAP 160 120 60",
    # 200 px to the right in 150 ms: the back swipe.
    "swipe": "TOUCH_DRAG 40 120 240 120 150",
}


def ports() -> list[str]:
    return sorted(glob.glob("/dev/serial/by-id/usb-TinyUSB_Crosspad_*-if00")
                  or glob.glob("/dev/cu.usbmodem1*"))


def ask(s: serial.Serial, verb: str, want: str, secs: float) -> str:
    """The reply to @p verb: its first line holding @p want, or all that came."""
    s.reset_input_buffer()
    s.write((verb + "\r\n").encode())
    buf = b""
    end = time.time() + secs
    while time.time() < end:
        buf += s.read(4096)
        if want.encode() in buf and buf.endswith(b"\n"):
            break
    return buf.decode(errors="replace")


def open_board(wait_s: float) -> serial.Serial | None:
    end = time.time() + wait_s
    while time.time() < end:
        for p in ports():
            try:
                return serial.Serial(p, 115200, timeout=0.02)
            except (serial.SerialException, OSError):
                pass
        time.sleep(0.01)
    return None


def reset_log(s: serial.Serial) -> tuple[int, list[str]]:
    """(newest reset's number, its rows)."""
    text = ""
    for _ in range(3):
        text = ask(s, "RESET_LOG", "RSTLOG:", 3.0)
        if "RSTLOG:" in text:
            break
    rows = [l.strip() for l in text.splitlines() if re.match(r"\s*#\d+ ", l)]
    m = re.search(r"#(\d+) ", text)
    return (int(m.group(1)) if m else -1, rows)


def one_round(verb: str, log) -> int:
    s = open_board(20.0)
    if not s:
        log("no CrossPad on CDC")
        return 2
    head, _ = reset_log(s)
    s.close()
    if head < 0:
        log("RESET_LOG did not answer (lease? USB profile?)")
        return 2

    reset = subprocess.Popen([sys.executable, os.path.join(HERE, "bench.py"), "hil", "console", "--reset"],
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    # The port goes away with the reset and comes back with the new boot.
    end = time.time() + 8.0
    while ports() and time.time() < end:
        time.sleep(0.005)
    if ports():
        reset.wait()
        log("the reset did not take the board off USB (console busy? lease?)")
        return 2
    gone = time.time()
    s = open_board(15.0)
    if not s:
        reset.wait()
        log("the board did not come back on CDC")
        return 2
    up = time.time()
    log(f"CDC back {up - gone:.2f} s after it went")

    landed = None          # seconds after the port came back
    in_splash = False
    # One contact, not a stream of them: a line sent before the command loop
    # runs waits in its queue and is served the moment the loop starts, and a
    # contact left over would land on the launcher.
    try:
        while time.time() - up < 8.0:
            reply = ask(s, verb, "\n", 1.0)
            if "OK" in reply:
                landed = time.time() - up
                tree = ask(s, "UI_TREE", "UI", 1.0)
                in_splash = "not_ready" in tree
                break
            if "no_panel" in reply:      # the touch indev is not attached yet
                time.sleep(0.03)
    except (serial.SerialException, OSError):
        pass                # the port went: a reboot, RESET_LOG below says why
    try:
        s.close()
    except Exception:
        pass
    if landed is None:
        log("no contact was accepted in 8 s")
    else:
        log(f"contact accepted {landed:.2f} s after CDC came back; screen "
            f"{'not up yet (in the splash)' if in_splash else 'already up or no answer'}")

    reset.wait()
    time.sleep(6.0)        # a panic's reboot, and its splash, are over by now
    s = open_board(30.0)
    if not s:
        log("the board is gone from CDC after the contact")
        return 1
    new_head, rows = reset_log(s)
    tree = ask(s, "UI_TREE", "UITREE: end", 3.0)
    s.close()
    fresh = [r for r in rows if int(re.match(r"#(\d+)", r).group(1)) > head]
    for r in fresh:
        log("  " + r)
    if any("PANIC" in r for r in fresh):
        log("FAIL: the board panicked")
        return 1
    if len(fresh) != 1:
        log(f"FAIL: {len(fresh)} resets since the start, expected the one made here")
        return 1
    if not in_splash:
        log("the contact came too late to prove anything")
        return 2
    if "UITREE:" not in tree:
        log("FAIL: no screen after the boot (UI_TREE)")
        return 1
    log("PASS: one reset (ours), no panic, the screen came up")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--gesture", choices=sorted(GESTURES), default="tap")
    ap.add_argument("--rounds", type=int, default=1)
    args = ap.parse_args()

    t0 = time.time()

    def log(msg: str) -> None:
        print(f"[{time.time() - t0:6.1f}] {msg}", flush=True)

    worst = 0
    for i in range(args.rounds):
        log(f"round {i + 1}/{args.rounds}: {args.gesture} in the splash")
        r = one_round(GESTURES[args.gesture], log)
        if r == 1:
            return 1
        worst = max(worst, r)
    return worst


if __name__ == "__main__":
    sys.exit(main())
