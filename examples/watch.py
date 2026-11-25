#!/usr/bin/env python3
"""Show what rpbridge receives from the console, with telemetry. Read-only: sends nothing.

  .venv/bin/python examples/watch.py      # after: python3 -m venv .venv && .venv/bin/pip install -e "python[view]"
  .venv/bin/python examples/watch.py --no-window
"""

import argparse
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))
from rpbridge_client import SHM_DEFAULT_NAME, FrameRingReader, TelemetryReceiver  # noqa: E402


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--shm", default=SHM_DEFAULT_NAME)
    ap.add_argument("--telem-port", type=int, default=47002)
    ap.add_argument("--no-window", action="store_true")
    a = ap.parse_args()
    frames = FrameRingReader(a.shm)
    if not frames.open(wait_s=10.0):
        sys.exit(f"no frames in /{a.shm}: start `build/rpbridge run` (or `build/rpbridge selftest`) first")
    tel = TelemetryReceiver(port=a.telem_port).start()
    cv2 = None
    if not a.no_window:
        import cv2  # noqa: PLC0415
    n, t0 = 0, time.monotonic()
    while True:
        f = frames.wait(timeout_s=1.0)
        if f is None:
            print("no new frame for 1 s")
            continue
        n += 1
        if time.monotonic() - t0 >= 1.0:
            t, _ = tel.latest()
            lat_ms = (time.monotonic_ns() - f.t_capture_ns) / 1e6
            state = "no telemetry" if t is None else (
                f"session={t.session} pad={t.gamepad} override={t.override} decode={t.decode_fps:.0f} fps")
            print(f"{n / (time.monotonic() - t0):5.1f} fps  {f.width}x{f.height}  age {lat_ms:4.1f} ms  {state}")
            n, t0 = 0, time.monotonic()
        if cv2 is not None:
            cv2.imshow("rpbridge", f.bgr())
            if cv2.waitKey(1) & 0xFF in (27, ord("q")):
                break


if __name__ == "__main__":
    main()
