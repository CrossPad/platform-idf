#!/usr/bin/env python3
"""PLAY pressed while the kits' engine is away on a freeze visit: does the song play on?

Arrange freezes a kit track ARM is not on by handing it the one kits' engine (live_kit(),
a "visit"). This changes kit track 1's kit with the song stopped, waits for the visit to
begin, presses PLAY and watches ASONG for six seconds. A song that reads play=0 by itself
is the failure: the engine went back to the armed track ~1.5 s after PLAY, the kit load
that followed was a whole take, and a whole take gives the song's rings back
(native_sampler_take_kit() -> song_engine_release_arena()).

Needs the song CAP_MIXED (tools/hil_track_capacity.py --mix mixed). Outputs are muted for
the run. Exit 0 every PLAY played on, 1 a song stopped, 2 setup.

  python3 tools/hil_play_during_kit_visit.py            # six PLAYs, 1.5 / 3 / 5 s after the kit change
"""
from __future__ import annotations

import argparse
import sys
import time

from hil_perf_song import BenchError, Board, fields, wait_song_ready
from hil_track_capacity import tracks

DRUM_PATHS = ["/crosspad/drums/808_MACHINE_1/kit.json", "/crosspad/drums/POP_ICONIC/kit.json"]
WAITS = (1.5, 3.0, 5.0)


def state(b: Board) -> tuple[str, str]:
    """play and position, and each of the first three tracks' freeze state and live route
    (ATRK fz: 1 frozen, 2 stale, 3 freezing; live 0 = the track the kits' engine plays)."""
    a = fields(b.cmd("ASONG", "ASONG:"))
    trk = " ".join(f"t{r.get('t')}:fz={r.get('fz')},live={r.get('live')}" for r in tracks(b)[:3])
    return a.get("play", ""), f"play={a.get('play')} pos={a.get('pos')}  {trk}"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plays", type=int, default=6)
    args = ap.parse_args()
    stops = 0
    try:
        b = Board()
        if fields(b.cmd("UI_STATE", "UI:")).get("app") not in ("Arrange", "-", ""):
            raise BenchError("another app is open: the board is in use")
        b.cmd("AUDIO_MUTE 0 1", "OK")
        b.cmd("AUDIO_MUTE 1 1", "OK")
        try:
            b.cmd("APP_START Arrange", "OK")
            time.sleep(2)
            b.cmd("ASONG OPEN CAP_MIXED", "ASONG:", 5)
            wait_song_ready(b, "CAP_MIXED", 30)
            b.cmd("ASONG ARM 0", "ASONG:")
            time.sleep(6)
            for i in range(args.plays):
                wait = WAITS[i % len(WAITS)]
                b.cmd(f"ASONG TRACKKIT 1 {DRUM_PATHS[i % 2]}", "ASONG:", 5)
                time.sleep(wait)
                print(f"PLAY {i + 1}: {wait} s after the kit change   {state(b)[1]}", flush=True)
                b.cmd("ASONG PLAY 0", "ASONG:", 5)
                t0 = time.time()
                stopped = False
                while time.time() - t0 < 6 and not stopped:
                    play, line = state(b)
                    stopped = play == "0"
                    time.sleep(0.1)
                if stopped:
                    stops += 1
                    eng = fields(b.cmd("SMPL_ENGINE", "SMPLENG:"))
                    dbg = fields(b.cmd("ASONG_DBG", "ASONGDBG:"))
                    print(f"   STOPPED {time.time() - t0:.1f} s after PLAY   {line}\n"
                          f"   engine={eng.get('engine')} kit={eng.get('kit')} ringcap={dbg.get('ringcap')}", flush=True)
                else:
                    print(f"   played on   {line}", flush=True)
                b.cmd("ASONG STOP", "ASONG:")
                time.sleep(8)
        finally:
            b.cmd("ASONG STOP", "ASONG:")
            b.cmd(f"ASONG TRACKKIT 1 {DRUM_PATHS[0]}", "ASONG:", 5)
            b.cmd("AUDIO_MUTE 0 0", "OK")
            b.cmd("AUDIO_MUTE 1 0", "OK")
    except BenchError as e:
        print(f"setup: {e}", file=sys.stderr)
        return 2
    print(f"{'FAIL' if stops else 'OK'}: the song stopped by itself in {stops} of {args.plays} PLAYs")
    return 1 if stops else 0


if __name__ == "__main__":
    sys.exit(main())
