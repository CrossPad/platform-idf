#!/usr/bin/env python3
"""The panel-brightness ladder: drive LCDbrightness on a board and judge what the camera saw.

Two jobs, one file:

  ladder   set a list of LCDbrightness values on a real board (through the settings
           backup path, which applies live: SETTINGS_EXPORT -> edit -> fs_transfer push ->
           SETTINGS_IMPORT), photograph each level, and record what the board itself
           reported. It ends by importing the untouched backup, so the board leaves as it
           was found. --pad holds the pad LEDs low during the sweep, because sixteen
           WS2812s at their default level (100 of 255) wash the scene out and the camera then rebalances the whole
           frame.

  judge    read those frames back and print the two numbers that survive a webcam's
           automatic gain -- the panel's radiance against a same-frame reference beside the
           board, and the contrast inside the panel rectangle. Absolute pixel values from a
           webcam mean nothing (its iris/gain/white balance move between frames); ratios
           taken inside one frame do.

Why: the panel's floor used to be 5 and a panel at 5 is indistinguishable from one at 0 --
the dead band is real and it is why `kLcdBrightnessMinPct` in crosspad-core is 10, with the
table this tool produces in docs/subsystems/display-brightness.md. A floor chosen from a
datasheet would be a guess; this one is a photograph.

    python3 tools/panel_ladder.py ladder --levels 100,60,40,25,18,12,10,8,5,3,0 --pad 12
    python3 tools/panel_ladder.py judge --out out/panel-ladder

Needs: a CrossPad on CDC (or pass --no-hub like the other bench tools), crosspad-hil
(found the way bench.py finds it), ffmpeg for the camera (--camera or $CROSSPAD_CAMERA,
binary at $CROSSPAD_FFMPEG else ffmpeg on PATH). Stdlib only -- the frames are measured
with ffmpeg's own area-average crop, not numpy.
"""
from __future__ import annotations

import argparse
import csv
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from bench import hil_path  # the repo's own way of finding crosspad-hil  # noqa: E402


def sh(cmd, timeout=120):
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    return ((p.stdout or "") + (p.stderr or "")).strip()


def ffmpeg_exe() -> str | None:
    """The camera's other half. Never a hard-coded install path -- this machine has moved
    the ffmpeg directory once already and a tool with it baked in just stops working."""
    env = os.environ.get("CROSSPAD_FFMPEG")
    if env and (os.path.exists(env) or shutil.which(env)):
        return env
    for name in ("ffmpeg", "ffmpeg.exe"):
        found = shutil.which(name)
        if found:
            return found
    return None


def hil_exe() -> str | None:
    """Where crosspad-hil lives. bench.hil_path() is the shared answer; the two fallbacks
    are for a bench that keeps the two checkouts side by side (the Windows venv puts its
    entry points in `Scripts/`, not `bin/`) and for a host that wants to name it outright.
    With task/hil-discovery-windows merged, the sibling candidate is already in bench.py's
    list and these two lines become the belt to its braces."""
    exe = hil_path()
    if exe:
        return exe
    env = os.environ.get("CROSSPAD_HIL")
    if env and os.path.exists(env):
        return env
    here = Path(__file__).resolve().parent.parent
    for cand in (here.parent / "crosspad-hil" / ".venv" / "Scripts" / "crosspad-hil.exe",
                 here.parent / "crosspad-hil" / ".venv" / "bin" / "crosspad-hil"):
        if cand.exists():
            return str(cand)
    return None


def cdc(verb: str, port: str | None, extra: list[str], timeout_ms: int = 6000) -> str:
    exe = hil_exe()
    if not exe:
        raise SystemExit("crosspad-hil not found: put it on PATH, set $CROSSPAD_HIL to its "
                         "executable, or keep the two checkouts side by side")
    cmd = [exe]
    if extra:
        cmd += list(extra)
    if port:
        cmd += ["-d", port]
    cmd += ["cdc", verb, "--timeout", str(timeout_ms)]
    return sh(cmd)


def settings_status(port, extra):
    for _ in range(40):
        s = cdc("SETTINGS_STATUS", port, extra)
        if "busy=0" in s:
            return s
        time.sleep(0.3)
    return cdc("SETTINGS_STATUS", port, extra)


def grab_frame(out_png: Path, camera: str, seconds: float = 2.0) -> bool:
    """One fresh frame. dshow hands ffmpeg buffered frames, so the capture keeps rewriting
    the same file for a couple of seconds and the last write is the newest scene."""
    ff, src = ffmpeg_exe(), (f"video={camera}" if camera else None)
    if not ff or not src:
        print("no camera capture without $CROSSPAD_FFMPEG (or ffmpeg on PATH) and --camera")
        return False
    sh([ff, "-hide_banner", "-loglevel", "error", "-f", "dshow",
        "-rtbufsize", "400k", "-fflags", "nobuffer", "-i", src,
        "-t", str(seconds), "-update", "1", str(out_png)], timeout=60)
    return out_png.exists() and out_png.stat().st_size > 1000


def ladder(args) -> int:
    extra = ["--no-hub"] if args.no_hub else []
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    got = cdc("SETTINGS_EXPORT", args.port, extra)
    remote_src = ""
    m = re.search(r"OK (\S+)", got)
    if m:
        remote_src = m.group(1)
    if not remote_src:
        print(f"SETTINGS_EXPORT did not answer with a path: {got[:80]}")
        return 2
    local_backup = out / "settings_backup.json"
    sh([sys.executable, str(HERE / "fs_transfer.py"), *(["-p", args.port] if args.port else []),
        "pull", remote_src, str(local_backup)])
    base = json.loads(local_backup.read_text(encoding="utf-8"))
    if "settings" not in base:
        print(f"unexpected backup file, keys={list(base)[:5]}")
        return 2
    print(f"board settings: lcd={base['settings'].get('LCDbrightness')} "
          f"rgb={base['settings'].get('RGBbrightness')} (saved to {local_backup.name})")

    remote = args.remote
    rows = []
    for lvl in [int(x) for x in args.levels.split(",") if x.strip()]:
        s = dict(base["settings"])
        s["LCDbrightness"] = lvl
        if args.pad is not None:
            s["RGBbrightness"] = args.pad
        local = out / f"settings_lcd{lvl:03d}.json"
        local.write_text(json.dumps({"kind": base.get("kind", "crosspad-settings"),
                                     "version": base.get("version", 2), "settings": s}),
                         encoding="utf-8")
        push = sh([sys.executable, str(HERE / "fs_transfer.py"),
                   *(["-p", args.port] if args.port else []), "push", str(local), remote])
        if "Wrote" not in push and "OK" not in push:
            print(f"  push failed at {lvl}: {push[:100]}")
            return 3
        imp = cdc(f"SETTINGS_IMPORT {remote}", args.port, extra)
        st = settings_status(args.port, extra)
        ui = cdc("UI_STATE", args.port, extra)
        led = cdc("LED_STATE", args.port, extra)
        one = lambda pat, t: (re.search(pat, t).group(1) if re.search(pat, t) else "")
        png = out / f"lcd{lvl:03d}.png"
        ok = grab_frame(png, args.camera, args.hold)
        row = {"lcd_asked": lvl, "pad_asked": args.pad, "ui_lcd": one(r"lcd=(\d+)", ui),
               "ui_rgb": one(r"rgb=(\d+)", ui), "led_bri": one(r"bri=(\d+)", led),
               "led_cfgbri": one(r"cfgbri=(\d+)", led), "frame": png.name if ok else "",
               "import": imp.splitlines()[0] if imp else "", "status": st.splitlines()[0] if st else ""}
        rows.append(row)
        print(f"  lcd={lvl:>3} asked -> board says lcd={row['ui_lcd']:>3} rgb={row['ui_rgb']:>3} "
              f"led_bri={row['led_bri']:>3} cfgbri={row['led_cfgbri']:>3} frame={row['frame'] or 'FAILED'}")
        time.sleep(0.5)

    with (out / "sweep.csv").open("w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)

    # leave the board as it was found (or at --leave-lcd if the sweep was proving a fix)
    back = dict(base)
    if args.leave_lcd is not None:
        back["settings"]["LCDbrightness"] = max(args.leave_lcd, 0)
    rpath = out / "settings_restore.json"
    rpath.write_text(json.dumps(back), encoding="utf-8")
    sh([sys.executable, str(HERE / "fs_transfer.py"), *(["-p", args.port] if args.port else []),
        "push", str(rpath), remote])
    cdc(f"SETTINGS_IMPORT {remote}", args.port, extra)
    print("  restored:", settings_status(args.port, extra)[:60])
    sh([sys.executable, str(HERE / "fs_transfer.py"), *(["-p", args.port] if args.port else []),
        "rm", remote])
    print(f"frames and sweep.csv in {out}")
    return 0


def gray_rect(frame: Path, rect: str) -> list[int]:
    """A rectangle of the frame as a small, area-averaged gray grid (BT.601 luma)."""
    ff = ffmpeg_exe()
    if not ff:
        return []
    w, h, x, y = (int(v) for v in rect.split(","))
    p = subprocess.run([ff, "-hide_banner", "-loglevel", "error", "-i", str(frame),
                        "-vf", f"crop={w}:{h}:{x}:{y},scale=32:32:flags=area",
                        "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "gray", "-"],
                       capture_output=True)
    if p.returncode != 0 or len(p.stdout) < 1024:
        return []
    return list(p.stdout[:1024])


def judge(args) -> int:
    if not ffmpeg_exe():
        print("ffmpeg not found -- set $CROSSPAD_FFMPEG (or CROSSPAD_FFMPEG in the environment) "
              "or put ffmpeg on PATH; the tool never hard-codes an install path")
        return 2
    out = Path(args.out)
    levels = [int(x) for x in args.levels.split(",")] if args.levels else []
    rows = []
    for lvl in levels:
        f = out / f"lcd{lvl:03d}.png"
        if not f.exists():
            continue
        panel = gray_rect(f, args.panel_rect)
        desk = gray_rect(f, args.desk_rect)
        if not panel or not desk:
            print(f"lcd={lvl:>3}: could not read the rectangles (wrong --panel-rect?)")
            return 2
        pm = sum(panel) / len(panel)
        dm = sum(desk) / len(desk)
        ordered = sorted(panel)
        p05 = ordered[int(0.05 * len(ordered))]
        p95 = ordered[int(0.95 * len(ordered))]
        rows.append({"lcd": lvl, "panel_mean": round(pm, 1), "desk_mean": round(dm, 1),
                     "panel_over_desk": round(pm / max(dm, 1.0), 3), "spread_p95_p5": p95 - p05})
        print(f"lcd={lvl:>3}  panel/desk={rows[-1]['panel_over_desk']:>7}  spread={rows[-1]['spread_p95_p5']:>4}")
    if not rows:
        print(f"no frames for those levels in {out} (run the ladder first)")
        return 2
    with (out / "radiance.csv").open("w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {out / 'radiance.csv'}")
    print("reading the table: a spread near the lowest row is what an unlit panel looks like; "
          "levels inside that band are a screen nobody can read.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="panel brightness ladder, measured with a camera")
    sub = ap.add_subparsers(dest="cmd", required=True)

    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--out", default="out/panel-ladder")
    common.add_argument("--port", default="", help="CDC port (else crosspad-hil picks the board)")
    common.add_argument("--no-hub", action="store_true", help="talk to the board without the MIDI hub")
    common.add_argument("--camera", default=os.environ.get("CROSSPAD_CAMERA", ""),
                        help="dshow device name, e.g. 'OBSBOT Tiny 2 StreamCamera'")

    l = sub.add_parser("ladder", parents=[common], help="drive the level, photograph each one")
    l.add_argument("--levels", default="100,60,40,25,18,12,10,8,5,3,0")
    l.add_argument("--pad", type=int, default=12, help="hold RGBbrightness (0-255) here during the sweep")
    l.add_argument("--remote", default="/sdcard/panel-ladder.json",
                   help="where on the board the patched settings go (must be /sdcard/ or /spiflash/)")
    l.add_argument("--hold", type=float, default=2.0, help="seconds of video per frame")
    l.add_argument("--leave-lcd", type=int, default=None, help="level to leave the board at")

    j = sub.add_parser("judge", parents=[common], help="radiance and contrast of the frames")
    j.add_argument("--levels", default="", help="default: read sweep.csv written by ladder")
    j.add_argument("--panel-rect", default="320,250,780,600", help="w,h,x,y on the panel")
    j.add_argument("--desk-rect", default="300,200,300,300", help="w,h,x,y on the desk beside it")

    args = ap.parse_args()
    if args.cmd == "judge" and not args.levels:
        sweep = Path(args.out) / "sweep.csv"
        if not sweep.exists():
            print("pass --levels, or run the ladder so sweep.csv exists")
            return 2
        args.levels = ",".join(r["lcd_asked"] for r in csv.DictReader(sweep.open(encoding="utf-8")))
    return ladder(args) if args.cmd == "ladder" else judge(args)


if __name__ == "__main__":
    sys.exit(main())
