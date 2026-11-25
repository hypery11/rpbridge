# rpbridge-client

Python client for [rpbridge](../README.md). MIT-licensed.

```bash
pip install -e python            # from the repository root; add [view] for OpenCV
```

```python
from rpbridge_client import FrameRingReader, CommandSender, TelemetryReceiver, Pad, CMD_AUTOPILOT, stick_from_float

frames = FrameRingReader()          # /rpb_frames
frames.open(wait_s=5.0)
f = frames.wait(timeout_s=1.0)      # newest frame: f.width, f.height, f.nv12(), f.gray(), f.bgr()

tel = TelemetryReceiver().start()   # about 100 Hz; tel.latest() -> (Telemetry, receive time)
pad = CommandSender()
pad.send(Pad(lx=stick_from_float(0.3)), CMD_AUTOPILOT)   # resend at least every 100 ms, or the console goes neutral
```

See [`examples/`](../examples/) and [PROTOCOL.md](../PROTOCOL.md).
