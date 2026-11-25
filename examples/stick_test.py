#!/usr/bin/env python3
"""Sweep the left stick slowly left and right for a few seconds, then let go.

Run it in a menu or a safe spot. Touch your controller at any time to take over: rpbridge always lets the human win,
and the console goes neutral within 100 ms after this script stops sending.

  .venv/bin/python examples/stick_test.py --seconds 4
"""

import argparse
import math
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))
from rpbridge_client import CMD_AUTOPILOT, CommandSender, Pad, TelemetryReceiver, stick_from_float  # noqa: E402


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seconds", type=float, default=4.0)
    ap.add_argument("--amplitude", type=float, default=0.4, help="0..1 of full stick")
    a = ap.parse_args()
    tel = TelemetryReceiver().start()
    pad = CommandSender()
    t0 = time.monotonic()
    while (t := time.monotonic() - t0) < a.seconds:
        x = a.amplitude * math.sin(2 * math.pi * t / 2.0)
        pad.send(Pad(lx=stick_from_float(x)), CMD_AUTOPILOT)
        time.sleep(0.02)  # 50 Hz, well inside the 100 ms watchdog
    pad.send(Pad(), CMD_AUTOPILOT)
    t_last, _ = tel.latest()
    print("done" if t_last is None else f"done (console received our values: {t_last.ap_output})")


if __name__ == "__main__":
    main()
