#!/usr/bin/env python3
"""A file upload the board cannot store: the next command is still answered.

Fills the board's own 4 MB flash disk (`/spiflash`, used by nothing else) with
one `FS_PUT` that is larger than the disk. The write is refused part-way
(`FS_ERR write`), the host stops sending, as `fs_transfer.py` and the browser
do, and after 0.3 s asks `FS_ROOTS` once a second.

Up to v1.2.3 the board stayed in binary mode after the refused write: every
command was stored as file data and pushed its 15 s stall timeout back, so
nothing was answered while a host kept asking.

  exit 0  the first `FS_ROOTS` after the error is answered, no stray error
          line follows, nothing is left on the disk
  exit 1  commands went unanswered, or a second error line came (the firmware)
  exit 2  no board, the upload never failed, or the disk is not empty (the bench)

  python3 tools/hil_fs_put_full.py
  python3 tools/hil_fs_put_full.py --asks 8     # how long to keep asking

Run it with crosspad-hil's python (it releases the MIDI hub's hold on the
port, as fs_transfer.py does) and under the bench lease.
"""
from __future__ import annotations

import argparse
import contextlib
import os
import sys
import time
import zlib

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fs_transfer as fx  # noqa: E402

REMOTE = "/spiflash/hil_fs_put_full.bin"
DISK = "/spiflash"
SETTLE_S = fx.FAIL_SETTLE_S


def lines_for(ser, seconds):
    """Every line the board sends within `seconds`, with its arrival time."""
    out = []
    end = time.time() + seconds
    old = ser.timeout
    ser.timeout = 0.05
    try:
        while time.time() < end:
            line = fx.readline(ser)
            if line:
                out.append((time.time(), line))
    finally:
        ser.timeout = old
    return out


def disk_used(ser):
    ser.write(b"FS_ROOTS\n")
    for _, line in lines_for(ser, 1.5):
        if line.startswith(f"FS_ROOTS: {DISK} "):
            return line.split()[3]
    return None


def upload_until_refused(ser, size):
    """Send like fs_transfer.stream(), stop at the first FS_ERR.
    Returns (acked bytes, sent bytes, error line or None)."""
    data = bytes((i * 31 + 7) & 0xFF for i in range(4096)) * (size // 4096)
    ser.write(f"FS_PUT {len(data)} {zlib.crc32(data):08x} {REMOTE}\n".encode())
    ser.timeout = 30
    first = fx.readline(ser)
    if not first.startswith("FS_READY"):
        return 0, 0, first or "no reply to FS_PUT"
    sent = acked = 0
    while sent < len(data):
        while sent < len(data) and sent - acked < fx.ACK_WINDOW * fx.CHUNK_SIZE:
            ser.write(data[sent:sent + fx.CHUNK_SIZE])
            sent += fx.CHUNK_SIZE
        line = fx.readline(ser)
        if line.startswith("OK "):
            acked = int(line[3:].split("/")[0])
        elif line.startswith("FS_ERR"):
            return acked, sent, line
        elif not line:
            return acked, sent, "no reply for 30 s"
    return acked, sent, None


def run(ser, asks):
    used = disk_used(ser)
    if used is None:
        print("bench: no FS_ROOTS row for", DISK)
        return 2
    print(f"{DISK} used before: {used}")

    acked, sent, err = upload_until_refused(ser, 5 * 1024 * 1024)
    t_err = time.time()
    print(f"upload: acked {acked}, sent {sent}, board said: {err}")
    if err is None or not err.startswith("FS_ERR write"):
        print("bench: the upload did not end in FS_ERR write")
        return 2

    time.sleep(SETTLE_S)
    answered_at = None
    stray = []
    for n in range(1, asks + 1):
        ser.write(b"FS_ROOTS\n")
        t_ask = time.time()
        got = lines_for(ser, 1.0)
        rows = [line for _, line in got if line.startswith("FS_ROOTS:")]
        stray += [line for _, line in got if line.startswith("FS_ERR")]
        print(f"  ask {n} at +{t_ask - t_err:.2f} s: "
              + (f"{len(rows)} rows" if rows else "no answer")
              + (f"  [{'; '.join(l for _, l in got if not l.startswith('FS_'))}]"
                 if any(not l.startswith('FS_') for _, l in got) else ""))
        if rows and answered_at is None:
            answered_at = n

    if answered_at != 1:
        # What a board that swallowed the asks needs to come back: silence.
        print("  silent for 17 s ...")
        late = lines_for(ser, 17.0)
        for t, line in late:
            print(f"  +{t - t_err:.2f} s unasked: {line}")
        stray += [line for _, line in late if line.startswith("FS_ERR")]

    ser.write(f"FS_STAT {REMOTE}.part\n".encode())
    left = [line for _, line in lines_for(ser, 1.5) if line.startswith("FS_STAT ")]
    used_after = disk_used(ser)
    print(f"{DISK} used after: {used_after}; .part file: {'left behind' if left else 'gone'}")

    if answered_at == 1 and not stray and not left and used_after == used:
        print("PASS: the first command after the refused write was answered")
        return 0
    if answered_at != 1:
        print(f"FAIL: first answer at ask {answered_at} of {asks}")
    if stray:
        print(f"FAIL: error lines nobody asked for: {stray}")
    if left or used_after != used:
        print("FAIL: the refused upload left data on the disk")
    return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-p", "--port", default=None)
    ap.add_argument("--asks", type=int, default=5, help="FS_ROOTS asks after the error, one a second")
    args = ap.parse_args()
    try:
        port = fx.ensure_port(args.port)
    except SystemExit:
        return 2
    with contextlib.ExitStack() as hub:
        try:
            hub.enter_context(fx.hub_released("hil_fs_put_full"))
        except fx.HilError as e:
            print(f"bench: {e}")
            return 2
        ser = fx.open_port(port)
        try:
            return run(ser, args.asks)
        except serial.SerialException as e:
            print(f"bench: serial error: {e}")
            return 2
        finally:
            ser.close()


if __name__ == "__main__":
    sys.exit(main())
