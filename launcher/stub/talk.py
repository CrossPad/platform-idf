#!/usr/bin/env python3
"""Drive the stub over the STM bridge console, step by step.

  talk.py PORT [STEP...]    STEP: a regex to wait for, or
                            ">start A"   a line to type
                            "!reset"     an EN pulse: a power-up to the board
                            "!wait 14"   seconds; anything printed is shown

Run it with crosspad-hil's Python: its way of opening the port does not reset
the board. Exit 0 when every step came, 1 with the missing one. No steps: just listen.
"""
import re
import sys
import time

from crosspad_hil.serial_open import open_serial, reset_pulse

STEP_TIMEOUT_S = 60


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    port = open_serial(sys.argv[1], timeout=0.05)
    text, pos = "", 0

    def pump() -> None:
        nonlocal text
        got = port.read(4096).decode(errors="replace")
        text += got
        sys.stdout.write(got)
        sys.stdout.flush()

    for step in sys.argv[2:]:
        if step.startswith(">"):
            port.write(step[1:].encode() + b"\n")
        elif step == "!reset":
            reset_pulse(port)
        elif step.startswith("!wait "):
            end = time.time() + float(step[6:])
            while time.time() < end:
                pump()
        else:
            end = time.time() + STEP_TIMEOUT_S
            while not (hit := re.search(step, text[pos:])):
                if time.time() > end:
                    print(f"\nMISSING: {step}")
                    return 1
                pump()
            pos += hit.end()
    while len(sys.argv) == 2:
        pump()
    print("\nall steps seen")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
