#!/usr/bin/env python3
"""The assets verbs under bad input, on a board: ASSETS_DUMP with a length that
wraps in 32 bits, and assets uploads the board rejects.

  dump   ASSETS_DUMP 1 4294967295 must announce what is left of the partition
         (FS_DATA <size - 1>), send it and end with FS_OK and the right CRC.
  leak   --rejects N uploads of a 16-byte image with a wrong CRC, each answered
         ASSETS_ERROR crc_...; PSRAM free (MEM) must not go down by the 4 kB
         first-page buffer per upload. THIS ERASES /assets (an upload erases on
         its first chunk): reflash them after with fs_transfer.py assets.

Run it with crosspad-hil's python under a bench lease (bench.py hil ... claim).
Exit codes: 0 passed, 1 the firmware failed, 2 the bench is wrong.
"""

import argparse
import contextlib
import os
import re
import sys
import time
import zlib

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ota_flash import ensure_port, hub_released  # noqa: E402

WRAP_LEN = 0xFFFFFFFF
MAX_PARTITION = 16 * 1024 * 1024   # the whole flash: no partition is larger
PAGE = 4096


def ask(ser, line, prefix, timeout=10):
    ser.reset_input_buffer()
    ser.write((line + "\n").encode())
    end = time.time() + timeout
    while time.time() < end:
        got = ser.readline().decode(errors="ignore").strip()
        if got.startswith(prefix):
            return got
    return ""


def psram_free(ser):
    m = re.search(r"psram_free=(\d+)", ask(ser, "MEM", "MEM:"))
    return int(m.group(1)) if m else None


def check_dump(ser):
    head = ask(ser, f"ASSETS_DUMP 1 {WRAP_LEN}", "FS_")
    if not head.startswith("FS_DATA "):
        print(f"[FAIL] dump: expected FS_DATA, got {head!r}")
        return 1
    n = int(head.split()[1])
    if n > MAX_PARTITION:
        print(f"[FAIL] dump: the board announced FS_DATA {n}: the length was not cut "
              f"at the end of the partition. It now sends {n} bytes; reset it.")
        return 1
    ser.timeout = 30
    data = ser.read(n)
    if len(data) != n:
        print(f"[FAIL] dump: {len(data)}/{n} bytes arrived")
        return 1
    trailer = ""
    for _ in range(4):
        trailer = ser.readline().decode(errors="ignore").strip()
        if trailer:
            break
    want = f"FS_OK {zlib.crc32(data) & 0xFFFFFFFF:08x}"
    if trailer != want:
        print(f"[FAIL] dump: trailer {trailer!r}, expected {want!r}")
        return 1
    print(f"[PASS] dump: ASSETS_DUMP 1 {WRAP_LEN} -> FS_DATA {n} (partition {n + 1}), {trailer}")
    return 0


def check_leak(ser, rejects):
    image = bytes(16)
    wrong_crc = (zlib.crc32(image) ^ 1) & 0xFFFFFFFF
    before = None
    # Upload 0 is not counted: it unmounts LittleFS, which gives back far more
    # than one page and would hide the loss.
    for i in range(rejects + 1):
        if i == 1:
            time.sleep(1.0)
            before = psram_free(ser)
            if before is None:
                print("[ENV] leak: no MEM reply")
                return 2
        got = ask(ser, f"ASSETS_BEGIN {len(image)} {wrong_crc:08x}", "ASSETS_")
        if got != "ASSETS_READY":
            print(f"[ENV] leak: upload {i} not accepted: {got!r}")
            return 2
        ser.write(image)
        ser.timeout = 30
        got = ""
        while not got.startswith("ASSETS_"):
            got = ser.readline().decode(errors="ignore").strip()
            if not got:
                break
        if not got.startswith("ASSETS_ERROR crc_"):
            print(f"[FAIL] leak: upload {i} answered {got!r}, expected ASSETS_ERROR crc_")
            return 1
        time.sleep(0.4)   # the error animation, and the host pause the protocol asks for
    time.sleep(1.0)
    after = psram_free(ser)
    lost = before - after
    per = lost / rejects
    verdict = "FAIL" if lost >= rejects * PAGE * 3 // 4 else "PASS"
    print(f"[{verdict}] leak: {rejects} rejected uploads, psram_free {before} -> {after} "
          f"({lost:+d} B lost, {per:.0f} B per upload; a leaked first page is {PAGE})")
    return 1 if verdict == "FAIL" else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-p", "--port", default=None)
    ap.add_argument("--rejects", type=int, default=0,
                    help="rejected uploads to send (erases /assets); 0 skips the leak check")
    ap.add_argument("--no-dump", action="store_true", help="skip the ASSETS_DUMP check")
    args = ap.parse_args()

    try:
        port = ensure_port(args.port)
    except SystemExit:
        return 2
    with contextlib.ExitStack() as hub:
        hub.enter_context(hub_released("hil_assets_verbs"))
        try:
            ser = serial.Serial(port, 115200, timeout=5)
        except serial.SerialException as e:
            print(f"[ENV] cannot open {port}: {e}")
            return 2
        try:
            time.sleep(0.3)
            rc = 0
            if args.rejects:
                rc = max(rc, check_leak(ser, args.rejects))
            if not args.no_dump and rc != 2:
                rc = max(rc, check_dump(ser))
            return rc
        finally:
            ser.close()


if __name__ == "__main__":
    sys.exit(main())
