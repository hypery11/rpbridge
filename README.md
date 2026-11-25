<p align="center">
  <img src="docs/img/architecture.svg" alt="PS5 to rpbridge to your program: frames in shared memory, controller over UDP" width="820">
</p>

<h1 align="center">rpbridge</h1>

<p align="center">
  <b>A headless PS5 Remote Play client for macOS with a tiny local API.</b><br>
  Your program reads the console's picture from shared memory and sends controller input over UDP.<br>
  No capture card, no adapter, no Python inside the hot path.
</p>

<p align="center">
  <a href="https://github.com/hypery11/rpbridge/actions"><img alt="CI" src="https://github.com/hypery11/rpbridge/actions/workflows/ci.yml/badge.svg"></a>
  <img alt="macOS Apple silicon" src="https://img.shields.io/badge/macOS-Apple%20silicon-black">
  <img alt="License" src="https://img.shields.io/badge/license-AGPL--3.0%20%2B%20OpenSSL-blue">
  <img alt="Client license" src="https://img.shields.io/badge/protocol%20%26%20client-MIT-green">
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> · <a href="PROTOCOL.md">Protocol</a> · <a href="examples/">Examples</a> ·
  <a href="#built-with-rpbridge">Built with rpbridge</a> · <a href="README.zh-TW.md">中文</a>
</p>

<p align="center"><img src="docs/img/numbers.svg" alt="Measured without a console: 60 fps, 0.9 ms frame read, 2 ms command to telemetry, 39 of 39 interop checks" width="760"></p>

## Why

Remote Play already sends the console's picture to your Mac and your controller input back. rpbridge turns that
into a building block:

- **Frames in shared memory.** Hardware-decoded (VideoToolbox) NV12, up to 1080p60, in a lock-free ring. Every
  frame has a capture timestamp and a "first seen" timestamp, so you can measure real latency.
- **Controller over UDP.** 36-byte commands on `127.0.0.1`, 100 Hz telemetry back. Any language works.
- **The human always wins.** Touch your own controller and control returns to you at once. Stop sending and the
  console goes neutral within 100 ms. Your program cannot press buttons unless you allow them.
- **Testable without a console.** `rpbridge selftest` and `rpbridge decodetest` run the same shared-memory, UDP and
  arbitration code with synthetic frames or a video file.

It is built on [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng)'s libchiaki (v1.10.1, pinned), uses the
console's own pairing flow, and stays on your local network.

## What people build with it

- **Self-driving and other vision experiments** on a real console picture: see [openpilot-gta6](https://github.com/hypery11/openpilot-gta6),
  which drives a single-player open-world game with openpilot.
- **Accessibility:** custom or adaptive controllers, remapping, one-handed layouts, assistive inputs, all in your own code.
- **Input-to-photon latency measurements** for games and network setups.
- **Overlays and tooling** that need the picture: timers, practice tools, recorders.

Single-player and offline use only. Online cheating, account sharing and anything that breaks the console's
terms are out of scope (see [CONTRIBUTING.md](CONTRIBUTING.md#scope)).

## Quick start

You need an Apple-silicon Mac, Homebrew, and a PS5 on the same network with Remote Play enabled
(**Settings → System → Remote Play**).

```bash
git clone https://github.com/hypery11/rpbridge.git && cd rpbridge
scripts/build.sh                         # Homebrew packages, pinned chiaki-ng, build, unit tests (about a minute)
python3 -m venv .venv && .venv/bin/pip install -e "python[view]"   # the Python client (numpy, OpenCV)
.venv/bin/python tests/test_selftest_interop.py   # no console needed: frames, telemetry, arbitration, watchdog, ESTOP
```

Pair with your console once. On the PS5 open **Settings → System → Remote Play → Link Device** to get an 8-digit
PIN, then:

```bash
build/rpbridge discover                                   # finds the console and shows its IP
build/rpbridge register --host 192.0.2.10 --psn-account-id 'AbCdEfGhIjk=' --pin 12345678
build/rpbridge run --wake                                 # stream: /rpb_frames, UDP 47001 in / 47002 out
.venv/bin/python examples/watch.py                        # see what your program sees
```

`--psn-account-id` is your account's ID in base64. chiaki-ng's script prints it after a browser login:
`.venv/bin/pip install requests && .venv/bin/python third_party/chiaki-ng/scripts/psn-account-id.py` (the build fetched chiaki-ng
into `third_party/`). If you already paired chiaki-ng, import that pairing instead:
`python3 tools/import_chiaki_registration.py --list`.

The pairing file is a key to your console. rpbridge stores it with mode 0600. Never share it or commit it.

## Commands

| Command | What it does |
|---|---|
| `rpbridge discover [--host IP] [--json]` | Find consoles on the network: state, name, firmware |
| `rpbridge register --host IP --psn-account-id ID --pin PIN` | Pair once with the console's PIN |
| `rpbridge wake` | Wake a console from rest mode |
| `rpbridge run [--wake] [--resolution 1080p] [--fps 60] [--allow-buttons MASK] ...` | Stream: frames to shared memory, commands to the console |
| `rpbridge run --no-video` | Control only: keep the session, skip decoding |
| `rpbridge selftest` | No console: synthetic frames through the same code |
| `rpbridge decodetest --input FILE` | No console: feed an H.264/H.265 file through the decoder path |

Every command has `--help`. Logs go to stderr with timestamps: connection events, arbitration changes
(`AUTOPILOT -> NEUTRAL: watchdog`) and decode statistics every 5 s.

## Use it from your program

```python
from rpbridge_client import FrameRingReader, CommandSender, Pad, CMD_AUTOPILOT, stick_from_float

frames = FrameRingReader(); frames.open(wait_s=5)
frame = frames.wait()                        # frame.nv12(), frame.gray(), frame.bgr(), frame.t_capture_ns
CommandSender().send(Pad(lx=stick_from_float(0.3)), CMD_AUTOPILOT)
```

The client is in [`python/`](python/) (`.venv/bin/pip install -e python`). For other languages,
[PROTOCOL.md](PROTOCOL.md) has every byte. Both are MIT.

## Troubleshooting

| Symptom | Fix |
|---|---|
| "Remote Play on Console is already in use" | The console allows one Remote Play client. Close the official app, chiaki-ng, PlayStation Portal or another rpbridge. |
| `discover` finds nothing, `No route to host` | macOS asks for **Local Network** permission for your terminal app: **System Settings → Privacy & Security → Local Network**. |
| Picture freezes or tears | Use H.264 (the default). Try `--resolution 720p --bitrate 10000`, a wired console, 5 GHz Wi-Fi on the Mac. |
| Console is in rest mode | `run --wake`, and enable **Settings → System → Power Saving → Features Available in Rest Mode**. |
| Asked for the login passcode | Add `--login-pin 1234` or store `login_pin` in the pairing file. rpbridge never prompts. |
| Session ends at once | The pairing may have been removed on the console. Pair again. |

## Built with rpbridge

- [openpilot-gta6](https://github.com/hypery11/openpilot-gta6): openpilot drives a single-player open-world game on a stock PS5.

Add yours with a pull request.

## Contributing

Issues and pull requests are welcome. Read [CONTRIBUTING.md](CONTRIBUTING.md) first: it lists what is in scope and
what will be closed. Security problems go to [SECURITY.md](SECURITY.md), not to public issues.

## Legal

rpbridge is an independent project. It is not affiliated with, endorsed or sponsored by Sony Interactive
Entertainment or any game publisher. "PlayStation", "PS5" and "Remote Play" are trademarks of their owners, used
only to describe compatibility. You need your own console and your own account, and you are responsible for
following their terms.

Please do not report rpbridge problems to chiaki-ng: its maintainers do not support this kind of use.

## License

rpbridge links libchiaki statically and uses the same licence: **AGPL-3.0-only with the OpenSSL exception**
([LICENSE](LICENSE)). The protocol header, [PROTOCOL.md](PROTOCOL.md), the Python client and the examples are
**MIT**, so your own program can talk to rpbridge under any licence. See [REUSE.toml](REUSE.toml).
