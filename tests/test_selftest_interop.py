"""rpbridge selftest <-> Python end-to-end interop test (no PS5 needed).

Starts `rpbridge selftest` (shared memory rpb_bridge_test, command port 47101, telemetry port 47102, deliberately
not the defaults), then uses rpbridge_client.shm.FrameRingReader and rpbridge_client.udp.CommandSender / TelemetryReceiver to check:

  * Frame ring: about 60 fps, 1280x720 NV12, increasing frame_index, writer alive
  * Telemetry: about 100 Hz, SESSION flag, video statistics
  * Commands with CMD_AUTOPILOT show up in telemetry.output (TEL_AP_OUTPUT)
  * Default button allowlist = 0: autopilot buttons are always masked; --allow-buttons passes only the given bits
  * About 100 ms after commands stop, the watchdog trips (TEL_WATCHDOG, neutral output)
  * ESTOP forces neutral; AUTOPILOT flag 0 gives neutral output; invalid packets are ignored
  * SIGINT exits cleanly: neutral output, shared memory removed

Run (from the project root):
    .venv/bin/python tests/test_selftest_interop.py
    .venv/bin/python tests/test_selftest_interop.py --rpbridge build/rpbridge -v
Or with pytest: python3 -m pytest tests/test_selftest_interop.py
"""

from __future__ import annotations

import argparse
import os
import re
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
try:
    import rpbridge_client  # noqa: F401
except ImportError:  # fall back to the project root when not installed in editable mode
    sys.path.insert(0, str(ROOT / "python"))

from rpbridge_client import protocol as P  # noqa: E402
from rpbridge_client.shm import FrameRingReader  # noqa: E402
from rpbridge_client.udp import CommandSender, TelemetryReceiver  # noqa: E402

SHM_NAME = "rpb_bridge_test"
# Shared CI VMs (GitHub Actions sets CI=true) are much slower than a real Mac: timing thresholds are relaxed, functional checks stay strict
SLOW = os.environ.get("CI") == "true" or "--slow" in sys.argv
MIN_FPS = 25.0 if SLOW else 50.0
CMD_PORT = 47101
TELEM_PORT = 47102
DEFAULT_RPBRIDGE = ROOT / "build" / "rpbridge"

NEUTRAL = P.Pad()


class Results:
    """Collects the result and numbers of every check."""

    def __init__(self, verbose: bool) -> None:
        self.verbose = verbose
        self.items: list[tuple[str, bool, str]] = []
        self.numbers: dict[str, str] = {}

    def check(self, name: str, ok: bool, detail: str = "") -> bool:
        self.items.append((name, ok, detail))
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}{(': ' + detail) if detail else ''}", flush=True)
        return ok

    def number(self, key: str, value: str) -> None:
        self.numbers[key] = value

    @property
    def failed(self) -> list[str]:
        return [n for n, ok, _ in self.items if not ok]


class Bridge:
    """Runs rpbridge selftest as a subprocess; the log is written to a temp file."""

    def __init__(self, exe: Path, extra: list[str], log_dir: Path, tag: str) -> None:
        self.exe = exe
        self.extra = extra
        self.log_path = log_dir / f"rpbridge-{tag}.log"
        self.proc: subprocess.Popen | None = None

    def __enter__(self) -> "Bridge":
        args = [
            str(self.exe), "selftest", "--shm", SHM_NAME,
            "--cmd-port", str(CMD_PORT), "--telem-port", str(TELEM_PORT), *self.extra,
        ]
        self._log = open(self.log_path, "w")
        self.proc = subprocess.Popen(args, stdout=self._log, stderr=subprocess.STDOUT)
        return self

    def stop(self, timeout: float = 5.0) -> int | None:
        if self.proc is None:
            return None
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGINT)
            try:
                self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        return self.proc.returncode

    def __exit__(self, *exc) -> None:
        self.stop()
        self._log.close()

    def log_text(self) -> str:
        try:
            return self.log_path.read_text(errors="replace")
        except OSError:
            return ""


def wait_telem(rx: TelemetryReceiver, pred, timeout: float, poll: float = 0.0005):
    """Waits until a telemetry record satisfies pred (returns that record); returns None on timeout."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        t, _ = rx.latest()
        if t is not None and pred(t):
            return t
        time.sleep(poll)
    return None


def stream(tx: CommandSender, pad: P.Pad, flags: int, seconds: float, hz: float = 50.0) -> int:
    """Sends commands at a fixed rate; returns the send time of the last packet (monotonic_ns)."""
    period = 1.0 / hz
    t_end = time.monotonic() + seconds
    last = 0
    nxt = time.monotonic()
    while time.monotonic() < t_end:
        tx.send(pad, flags)
        last = time.monotonic_ns()
        nxt += period
        delay = nxt - time.monotonic()
        if delay > 0:
            time.sleep(delay)
    return last


def pad_str(p: P.Pad) -> str:
    return f"btn=0x{p.buttons:04x} lx={p.lx} ly={p.ly} rx={p.rx} ry={p.ry} l2={p.l2} r2={p.r2}"


def flags_str(f: int) -> str:
    names = [(P.TEL_SESSION, "SESSION"), (P.TEL_GAMEPAD, "GAMEPAD"), (P.TEL_OVERRIDE, "OVERRIDE"),
             (P.TEL_WATCHDOG, "WATCHDOG"), (P.TEL_AP_OUTPUT, "AP_OUTPUT"), (P.TEL_ESTOP, "ESTOP")]
    return "|".join(n for b, n in names if f & b) or "0"


def wait_for_shm_gone(name: str, timeout: float = 2.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        r = FrameRingReader(name)
        try:
            if not r.open(wait_s=0.0):
                return True
        finally:
            r.close()
        time.sleep(0.05)
    return False


# ---------------------------------------------------------------- Checks (pytest only collects test_selftest_interop)

def check_frames(res: Results, rx: TelemetryReceiver) -> None:
    print("Frame ring (shared memory)", flush=True)
    r = FrameRingReader(SHM_NAME)
    if not res.check("Open shared memory", r.open(wait_s=3.0), SHM_NAME):
        return
    res.check("Source tag", r.source == "selftest", f"source={r.source!r}")
    res.check("Header", r.slot_count == P.SHM_DEFAULT_SLOTS and r.max_w == 1920 and r.max_h == 1080,
              f"slots={r.slot_count} max={r.max_w}x{r.max_h} stride={r.slot_stride}")
    first = r.wait(1.0)
    ok = first is not None
    res.check("Read the first frame", ok)
    if not ok:
        r.close()
        return
    res.check("Format 1280x720 NV12", first.width == 1280 and first.height == 720 and first.fmt == P.FMT_NV12
              and first.data.shape == (1080, 1280), f"{first.width}x{first.height} fmt={first.fmt} shape={first.data.shape}")
    n, lat, idx = 0, [], []
    t0 = time.monotonic()
    while time.monotonic() - t0 < 3.0:
        f = r.wait(0.2)
        if f is None:
            continue
        n += 1
        lat.append((time.monotonic_ns() - f.t_capture_ns) / 1e6)
        idx.append(f.frame_index)
    dt = time.monotonic() - t0
    fps = n / dt
    res.number("shm_fps", f"{fps:.1f}")
    res.check("Frame rate ~60 fps", MIN_FPS <= fps <= 65.0, f"{fps:.1f} fps ({n} frames / {dt:.2f} s)")
    monotonic_idx = all(b > a for a, b in zip(idx, idx[1:]))
    res.check("frame_index increases", monotonic_idx and len(idx) > 10, f"{idx[0] if idx else '-'} -> {idx[-1] if idx else '-'}")
    if lat:
        med = statistics.median(lat)
        res.number("shm_reader_latency_ms", f"{med:.2f}")
        res.check("t_capture_ns uses the same clock as Python monotonic_ns", 0.0 <= med < 20.0,
                  f"median read latency {med:.2f} ms (max {max(lat):.2f} ms)")
    res.check("Few seqlock retries", r.retries <= 2, f"retries={r.retries}")
    res.check("Writer alive (heartbeat)", r.writer_alive(), f"heartbeat age {r.heartbeat_age_s() * 1000:.1f} ms")
    t = wait_telem(rx, lambda t: t.frames_decoded > 0, 1.0)
    if t is not None:
        res.check("Video statistics in telemetry", t.video_width == 1280 and t.video_height == 720 and MIN_FPS <= t.decode_fps <= 65,
                  f"frames_decoded={t.frames_decoded} {t.video_width}x{t.video_height} decode_fps={t.decode_fps:.2f}")
    r.close()


def check_telemetry_basics(res: Results, rx: TelemetryReceiver) -> None:
    print("Telemetry", flush=True)
    t = wait_telem(rx, lambda t: True, 3.0)
    if not res.check("Telemetry received", t is not None):
        return
    res.check("SESSION flag (selftest sets it too)", bool(t.flags & P.TEL_SESSION), flags_str(t.flags))
    res.check("Neutral output at start", t.output == NEUTRAL, pad_str(t.output))
    res.check("No command received yet", t.last_cmd_age_us == 0xFFFFFFFF and t.last_cmd_seq == 0,
              f"last_cmd_seq={t.last_cmd_seq} age={t.last_cmd_age_us:#x}")
    res.check("No WATCHDOG/ESTOP/AP_OUTPUT", not (t.flags & (P.TEL_WATCHDOG | P.TEL_ESTOP | P.TEL_AP_OUTPUT)),
              flags_str(t.flags))
    c0 = rx.count
    time.sleep(2.0)
    rate = (rx.count - c0) / 2.0
    res.number("telemetry_hz", f"{rate:.1f}")
    res.check("Telemetry rate ~100 Hz", 85.0 <= rate <= 110.0, f"{rate:.1f} Hz")


def check_autopilot(res: Results, rx: TelemetryReceiver, tx: CommandSender) -> None:
    print("AUTOPILOT commands -> telemetry.output", flush=True)
    pad = P.Pad(lx=12000, ly=-3000, rx=500, ry=-500, l2=17, r2=200)
    # measure the "send new value -> seen in telemetry" latency
    t_send = time.monotonic_ns()
    tx.send(pad, P.CMD_AUTOPILOT)
    t = wait_telem(rx, lambda t: t.output == pad, 0.5)
    if t is not None:
        res.number("cmd_to_telem_ms", f"{(t.t_ns - t_send) / 1e6:.2f}")
    stream(tx, pad, P.CMD_AUTOPILOT, 0.4)
    t, _ = rx.latest()
    ok = t is not None and t.output == pad
    res.check("Sticks/triggers passed through unchanged", ok, pad_str(t.output) if t else "no telemetry")
    if t is not None:
        res.check("TEL_AP_OUTPUT and no WATCHDOG", bool(t.flags & P.TEL_AP_OUTPUT) and not (t.flags & P.TEL_WATCHDOG),
                  flags_str(t.flags))
        res.check("last_cmd_seq/age", t.last_cmd_seq in (tx.seq, tx.seq - 1) and t.last_cmd_age_us < (150000 if SLOW else 50000),
                  f"seq={t.last_cmd_seq} (sent {tx.seq}) age={t.last_cmd_age_us / 1000:.1f} ms")
    # extreme values
    pad2 = P.Pad(lx=-32768, ly=32767, rx=-32767, ry=32767, l2=255, r2=0)
    stream(tx, pad2, P.CMD_AUTOPILOT, 0.2)
    t, _ = rx.latest()
    res.check("Extreme values (-32768..32767, 255)", t is not None and t.output == pad2, pad_str(t.output) if t else "-")


def check_coalescing(res: Results, rx: TelemetryReceiver, tx: CommandSender, bridge: Bridge) -> None:
    print("Output coalescing (commands at 500 Hz, all different -> at most 120 outputs/s)", flush=True)
    mark = len(bridge.log_text())
    period = 1.0 / 500.0
    t_end = time.monotonic() + 1.5
    nxt = time.monotonic()
    i, last = 0, NEUTRAL
    while time.monotonic() < t_end:
        i += 1
        last = P.Pad(lx=(i % 3000) * 10 + 1, r2=i % 256)
        tx.send(last, P.CMD_AUTOPILOT)
        nxt += period
        d = nxt - time.monotonic()
        if d > 0:
            time.sleep(d)
    # The last value appears at the latest after the next coalesced output (<= 1/120 s) plus one telemetry record (10 ms); wait longer on slow machines
    t = wait_telem(rx, lambda t, last=last: t.output == last, 1.0 if SLOW else 0.3)
    if t is None:
        t, _ = rx.latest()
    res.check("The last value is always sent (coalescing never drops it)", t is not None and t.output == last,
              f"last sent lx={last.lx} r2={last.r2} -> output {pad_str(t.output) if t else '-'}")
    time.sleep(1.2)  # wait for the next 1 s statistics line
    log = bridge.log_text()[mark:]
    applies = [int(m) for m in re.findall(r"invalid\), (\d+) outputs,", log)]
    rates = [float(m) for m in re.findall(r"\d+ commands \(([\d.]+)/s", log)]
    loops = [float(m) for m in re.findall(r"loop (\d+) Hz", log)]
    busy = [a for a, r in zip(applies, rates) if r > 200]
    if busy:
        res.number("coalesced_apply_per_s", f"{max(busy)} (commands {max(rates):.0f}/s)")
    res.check("At most 120 outputs per second (with far more commands)", bool(busy) and max(busy) <= 121 and max(busy) >= 100,
              f"outputs per second {applies}, command rates {rates}")
    if loops:
        res.number("arbitration_loop_hz_min", f"{min(loops):.0f}")
        res.check("Arbitration loop >= 250 Hz", min(loops) >= 250, f"loops per second {loops}")


def check_buttons_masked(res: Results, rx: TelemetryReceiver, tx: CommandSender, allow: int = 0) -> None:
    btn = P.BTN_CROSS | P.BTN_PS | P.BTN_R1 | P.BTN_OPTIONS
    pad = P.Pad(buttons=btn, lx=4000, r2=99)
    stream(tx, pad, P.CMD_AUTOPILOT, 0.3)
    t, _ = rx.latest()
    want = btn & allow
    ok = t is not None and t.output.buttons == want and t.output.lx == 4000 and t.output.r2 == 99
    label = "Default allowlist 0: all buttons masked" if allow == 0 else f"--allow-buttons 0x{allow:x}: only allowlisted buttons pass"
    res.check(label, ok, f"sent btn=0x{btn:04x} -> output btn=0x{t.output.buttons:04x} (expected 0x{want:04x})" if t else "-")


def check_watchdog(res: Results, rx: TelemetryReceiver, tx: CommandSender, rounds: int = 5) -> None:
    print("Watchdog (commands stop)", flush=True)
    trips_hi, trips_lo, ages = [], [], []
    for i in range(rounds):
        pad = P.Pad(lx=10000 + i, r2=150)
        t_last = stream(tx, pad, P.CMD_AUTOPILOT, 0.3)
        # follow telemetry record by record (check the latest every 0.5 ms; telemetry comes every 10 ms)
        prev_ok = None
        found = None
        deadline = time.monotonic() + 1.0
        last_seq = -1
        while time.monotonic() < deadline:
            t, _ = rx.latest()
            if t is not None and t.seq != last_seq:
                last_seq = t.seq
                if t.flags & P.TEL_WATCHDOG:
                    found = t
                    break
                prev_ok = t
            time.sleep(0.0005)
        if found is None:
            res.check(f"Round {i + 1}: watchdog trips", False, "no TEL_WATCHDOG within 1 s")
            continue
        hi = (found.t_ns - t_last) / 1e6
        trips_hi.append(hi)
        ages.append(found.last_cmd_age_us / 1000)
        if prev_ok is not None and prev_ok.t_ns > t_last:
            trips_lo.append((prev_ok.t_ns - t_last) / 1e6)
        neutral = found.output == NEUTRAL and not (found.flags & P.TEL_AP_OUTPUT)
        if not neutral:
            res.check(f"Round {i + 1}: neutral output on watchdog", False, f"{pad_str(found.output)} {flags_str(found.flags)}")
        time.sleep(0.05)
    if trips_hi:
        med = statistics.median(trips_hi)
        res.number("watchdog_trip_ms_median", f"{med:.1f}")
        res.number("watchdog_trip_ms_range", f"{min(trips_hi):.1f}-{max(trips_hi):.1f}")
        res.number("watchdog_age_at_trip_ms", f"{min(ages):.1f}-{max(ages):.1f}")
        lo_txt = f"; previous sample (not tripped yet) {min(trips_lo):.1f}-{max(trips_lo):.1f} ms" if trips_lo else ""
        res.check("Watchdog trips after about 100 ms (first telemetry with TEL_WATCHDOG)", all(98.0 <= x <= 135.0 for x in trips_hi),
                  f"{min(trips_hi):.1f}-{max(trips_hi):.1f} ms after the last command (median {med:.1f}, {len(trips_hi)} rounds)"
                  f"; last_cmd_age then {min(ages):.1f}-{max(ages):.1f} ms{lo_txt}")
        t, _ = rx.latest()
        res.check("Neutral output after watchdog", t is not None and t.output == NEUTRAL and not (t.flags & P.TEL_AP_OUTPUT),
                  f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")
    # resume sending commands -> watchdog clears
    pad = P.Pad(lx=-7000)
    stream(tx, pad, P.CMD_AUTOPILOT, 0.2)
    t, _ = rx.latest()
    res.check("Watchdog clears when commands resume", t is not None and t.output == pad and not (t.flags & P.TEL_WATCHDOG),
              f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")


def check_estop(res: Results, rx: TelemetryReceiver, tx: CommandSender) -> None:
    print("ESTOP and AUTOPILOT=0", flush=True)
    pad = P.Pad(lx=20000, ly=-20000, l2=100, r2=255, buttons=P.BTN_CROSS)
    stream(tx, pad, P.CMD_AUTOPILOT | P.CMD_ESTOP, 0.3)
    t, _ = rx.latest()
    ok = t is not None and t.output == NEUTRAL and (t.flags & P.TEL_ESTOP) and not (t.flags & P.TEL_AP_OUTPUT)
    res.check("ESTOP forces neutral (AUTOPILOT|ESTOP)", bool(ok), f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")
    time.sleep(0.3)  # stop sending ESTOP: the last packet is still ESTOP -> stays neutral
    t, _ = rx.latest()
    res.check("Stays neutral while ESTOP is the last command", t is not None and t.output == NEUTRAL and bool(t.flags & P.TEL_ESTOP),
              f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")
    pad2 = P.Pad(lx=3000, r2=40)
    stream(tx, pad2, P.CMD_AUTOPILOT, 0.2)
    t, _ = rx.latest()
    res.check("Recovers after a command without ESTOP", t is not None and t.output == pad2 and not (t.flags & P.TEL_ESTOP),
              f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")
    stream(tx, P.Pad(lx=25000, r2=255), 0, 0.2)
    t, _ = rx.latest()
    res.check("AUTOPILOT flag 0 -> neutral (no gamepad)", t is not None and t.output == NEUTRAL
              and not (t.flags & (P.TEL_AP_OUTPUT | P.TEL_WATCHDOG)), f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")


def check_invalid_packets(res: Results, rx: TelemetryReceiver, tx: CommandSender) -> None:
    print("Invalid packets", flush=True)
    good = P.Pad(lx=1111)
    stream(tx, good, P.CMD_AUTOPILOT, 0.15)
    t0, _ = rx.latest()
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    bad_magic = bytearray(P.pack_command(999999, time.monotonic_ns(), P.CMD_AUTOPILOT, P.Pad(lx=-30000)))
    bad_magic[0] ^= 0xFF
    bad_version = bytearray(P.pack_command(999998, time.monotonic_ns(), P.CMD_AUTOPILOT, P.Pad(lx=-30000)))
    bad_version[4] = 99
    for payload in (b"hello", bytes(bad_magic), bytes(bad_version), P.pack_command(1, 0, 1, P.Pad())[:-1]):
        s.sendto(payload, ("127.0.0.1", CMD_PORT))
    s.close()
    time.sleep(0.03)
    t1, _ = rx.latest()
    ok = t0 is not None and t1 is not None and t1.last_cmd_seq == t0.last_cmd_seq and t1.output.lx != -30000
    res.check("Packets with a wrong length/magic/version are ignored", ok,
              f"last_cmd_seq {t0.last_cmd_seq if t0 else '-'} -> {t1.last_cmd_seq if t1 else '-'}")


def check_shutdown(res: Results, rx: TelemetryReceiver, bridge: Bridge, tx: CommandSender) -> None:
    print("Shutdown (SIGINT)", flush=True)
    stream(tx, P.Pad(lx=15000, r2=200), P.CMD_AUTOPILOT, 0.2)
    rc = bridge.stop()
    res.check("Exit 0 after SIGINT", rc == 0, f"exit {rc}")
    time.sleep(0.05)
    t, _ = rx.latest()
    res.check("Last telemetry shows neutral output", t is not None and t.output == NEUTRAL and not (t.flags & P.TEL_AP_OUTPUT),
              f"{pad_str(t.output)} {flags_str(t.flags)}" if t else "-")
    res.check("Shared memory removed", wait_for_shm_gone(SHM_NAME))
    log = bridge.log_text()
    res.check("Log shows received commands and the neutral output", "[cmd] seq=" in log and "sent neutral output" in log)


def run_all(exe: Path, verbose: bool) -> int:
    if not exe.exists():
        print(f"{exe} not found; run scripts/build.sh first", file=sys.stderr)
        return 2
    res = Results(verbose)
    log_dir = Path(tempfile.mkdtemp(prefix="rpbridge-interop-"))
    rx = TelemetryReceiver(port=TELEM_PORT).start()
    tx = CommandSender(port=CMD_PORT)
    try:
        print(f"rpbridge selftest ({SHM_NAME}, commands {CMD_PORT}, telemetry {TELEM_PORT}; logs {log_dir})", flush=True)
        with Bridge(exe, ["--no-gamepad"], log_dir, "main") as b:
            check_telemetry_basics(res, rx)
            check_frames(res, rx)
            check_autopilot(res, rx, tx)
            check_coalescing(res, rx, tx, b)
            print("Button allowlist", flush=True)
            check_buttons_masked(res, rx, tx, allow=0)
            check_watchdog(res, rx, tx)
            check_estop(res, rx, tx)
            check_invalid_packets(res, rx, tx)
            check_shutdown(res, rx, b, tx)
            if verbose:
                print(b.log_text())

        # second instance: --allow-buttons passes only CROSS
        time.sleep(0.2)
        tx2 = CommandSender(port=CMD_PORT)
        with Bridge(exe, ["--no-gamepad", "--allow-buttons", hex(P.BTN_CROSS)], log_dir, "allow") as b2:
            wait_telem(rx, lambda t: t.flags & P.TEL_SESSION and t.last_cmd_age_us == 0xFFFFFFFF, 3.0)
            check_buttons_masked(res, rx, tx2, allow=P.BTN_CROSS)
            b2.stop()
        tx2.close()

        # third instance: physical controller path enabled (SDL)
        print("Physical gamepad path (SDL GameController)", flush=True)
        time.sleep(0.2)
        with Bridge(exe, ["--seconds", "2"], log_dir, "gamepad") as b3:
            t = wait_telem(rx, lambda t: t.flags & P.TEL_SESSION and t.last_cmd_age_us == 0xFFFFFFFF, 3.0)
            rc = b3.proc.wait(timeout=10) if b3.proc else None
            log = b3.log_text()
            has_pad = t is not None and bool(t.flags & P.TEL_GAMEPAD)
            res.check("SDL gamepad subsystem starts and exits cleanly", rc == 0 and "gamepad subsystem started" in log, f"exit {rc}")
            res.number("gamepad_present", "yes" if has_pad else "no")
            print(f"  [INFO] Physical gamepad: {'present (TEL_GAMEPAD)' if has_pad else 'none detected (human all 0; human override path not tested)'}")
    finally:
        rx.stop()
        tx.close()

    print("\nNumbers:")
    for k, v in res.numbers.items():
        print(f"  {k} = {v}")
    if res.failed:
        print(f"\n{len(res.failed)} failed: {', '.join(res.failed)} (logs in {log_dir})")
        return 1
    print(f"\nAll {len(res.items)} checks passed (logs in {log_dir})")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--rpbridge", type=Path, default=DEFAULT_RPBRIDGE, help="path to the rpbridge executable")
    ap.add_argument("-v", "--verbose", action="store_true", help="print the rpbridge log")
    ap.add_argument("--slow", action="store_true",
                    help="slow machine (CI): accept lower frame rates; also on when CI=true")
    args = ap.parse_args(argv)
    return run_all(args.rpbridge.resolve(), args.verbose)


def test_selftest_interop() -> None:
    """pytest entry point."""
    assert main([]) == 0


if __name__ == "__main__":
    sys.exit(main())
