# rpbridge local protocol (version 1)

rpbridge talks to other programs on the same Mac in two ways: decoded video frames in a POSIX shared-memory
ring, and controller commands and telemetry over UDP on `127.0.0.1`. Nothing is exposed to the network.

The C definitions are in [`include/rpb_protocol.h`](include/rpb_protocol.h). A Python implementation is in
[`python/rpbridge_client/`](python/rpbridge_client/). Both are MIT-licensed, so any program can use them.

- All integers are little-endian. Every struct is packed.
- Timestamps are `CLOCK_UPTIME_RAW` in nanoseconds. That is `clock_gettime_nsec_np(CLOCK_UPTIME_RAW)` in C and
  `time.monotonic_ns()` in Python on macOS, so the two sides can compare times directly.
- A reader must check `magic` and `version` and reject anything else.

## Video: shared-memory frame ring

Default name `/rpb_frames`. Python's `_posixshmem` takes the name without the leading slash. On macOS a name
can be at most 30 characters.

```
offset 0      header (128 bytes)
offset 128    slot 0: slot header (64 bytes) + image data
              slot 1 ...                                  (slot i starts at 128 + i * slot_stride)
```

### Header (128 bytes)

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | u32 | `0x46425052` ("RPBF") |
| 4 | `version` | u16 | 1 |
| 6 | `header_size` | u16 | 128 |
| 8 | `slot_count` | u32 | default 4 |
| 12 | `slot_stride` | u32 | bytes from one slot to the next, including its 64-byte header; a multiple of 4096 |
| 16 | `max_width`, `max_height` | u32, u32 | default 1920 x 1080 |
| 24 | `writer_pid` | u32 | |
| 28 | `flags` | u32 | bit 0: the writer is alive |
| 32 | `latest_seq` | u64 | sequence number of the newest complete frame; 0 = no frame yet |
| 40 | `writer_heartbeat_ns` | u64 | updated at least every 100 ms |
| 48 | `source` | char[16] | `remoteplay`, `selftest`, `decodetest`, `sim`... (NUL-terminated) |
| 64 | reserved | 64 bytes | |

### Slot header (64 bytes)

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `seq` | u64 | 0 while the slot is being written; set last |
| 8 | `t_capture_ns` | u64 | when the frame became available (decode finished) |
| 16 | `t_source_ns` | u64 | when this picture content first appeared; repeated frames keep the earlier time; 0 = unknown |
| 24 | `width`, `height` | u32, u32 | |
| 32 | `format` | u32 | 1 = NV12, 2 = BGR24 |
| 36 | `stride_y`, `stride_uv` | u32, u32 | version 1 is tightly packed: both equal `width` (BGR24: `width * 3`) |
| 44 | `data_size` | u32 | |
| 48 | `frame_index` | u32 | stream frame counter, from 1 |
| 52 | `flags` | u32 | bit 0: same content as the previous frame (a 30 fps game streamed at 60 fps) |
| 56 | reserved | 8 bytes | |

NV12 data is the Y plane (`stride_y * height` bytes) followed by the interleaved UV plane
(`stride_uv * height / 2` bytes). It is VideoToolbox's output as is, usually limited range.

### Reading without locks (seqlock)

The writer, for frame `n`:

1. `slot = n % slot_count`; set `slot.seq = 0`.
2. Write the image and the slot fields.
3. Release barrier, then `slot.seq = n`, then `header.latest_seq = n`.

The reader:

1. `L = latest_seq`; `slot = L % slot_count`.
2. `slot.seq` must equal `L`. Copy the data.
3. Read `slot.seq` again. If it is no longer `L`, the writer lapped you: retry.

With 4 slots at 60 fps a reader has about 50 ms to copy a frame.

## Control: UDP

| Port | Direction | Packet | Rate |
|---|---|---|---|
| 47001 | your program -> rpbridge | command, 36 bytes | as needed; must arrive at least every 100 ms while driving |
| 47002 | rpbridge -> your program | telemetry, 80 bytes | about 100 Hz |

Both ports bind to `127.0.0.1` only. Change them with `--cmd-port` and `--telem-port`.

Version 1 commands are not authenticated: any local program can send them. See
[SECURITY.md](SECURITY.md#trust-model-on-your-mac) for what that means and what version 2 will add.

### Command (36 bytes)

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | u32 | `0x43425052` ("RPBC") |
| 4 | `version` | u16 | 1 |
| 6 | `flags` | u16 | bit 0 `AUTOPILOT`: output these values; bit 1 `ESTOP`: output only the human pad |
| 8 | `seq` | u32 | increasing |
| 12 | `t_send_ns` | u64 | |
| 20 | `buttons` | u32 | `ChiakiControllerButton` bit mask; rpbridge applies `--allow-buttons` (default 0) |
| 24 | `lx`, `ly`, `rx`, `ry` | i16 x 4 | -32768..32767; negative x = left, negative y = up |
| 32 | `l2`, `r2` | u8, u8 | 0..255 |
| 34 | reserved | u16 | |

Packets with the wrong length, magic or version are dropped.

### Telemetry (80 bytes)

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | u32 | `0x54425052` ("RPBT") |
| 4 | `version` | u16 | 1 |
| 6 | `flags` | u16 | see below |
| 8 | `seq` | u32 | |
| 12 | `t_ns` | u64 | |
| 20 | `last_cmd_seq` | u32 | |
| 24 | `last_cmd_age_us` | u32 | `0xFFFFFFFF` = never received |
| 28 | `human` | pad (16 bytes) | the physical controller on the Mac (all zero without one) |
| 44 | `output` | pad (16 bytes) | what is being sent to the console now |
| 60 | `frames_decoded` | u32 | |
| 64 | `last_frame_t_ns` | u64 | |
| 72 | `video_width`, `video_height` | u16, u16 | |
| 76 | `decode_fps_x100` | u16 | decode rate over the last second x 100; 0 after 2 s without frames |
| 78 | reserved | u16 | |

A pad is `buttons` (u32), `lx, ly, rx, ry` (i16), `l2, r2` (u8), reserved (u16).

| Flag | Bit | Meaning |
|---|---|---|
| `SESSION` | 0 | connected to the console (always set by `selftest`) |
| `GAMEPAD` | 1 | a physical controller is connected to the Mac |
| `OVERRIDE` | 2 | a human is in control, held for 500 ms after the last input |
| `WATCHDOG` | 3 | the last command had `AUTOPILOT` but is older than 100 ms |
| `AP_OUTPUT` | 4 | the console is receiving your command values |
| `ESTOP` | 5 | the last command had `ESTOP` |
| `GAS_OVERRIDE` | 6 | a human is adding throttle on top of your command (not a takeover) |

## Who controls the console (arbitration)

rpbridge decides at 500 Hz, and again on every command, what the console receives:

```
human_active = controller connected and (|lx| > 8192 or |ly| > 16384 or |rx| > 8192 or |ry| > 8192
               or l2 > 30 or r2 > 30 or any button), held for 500 ms after the last activity
ap_fresh     = the last command had AUTOPILOT and arrived no more than 100 ms ago

ESTOP                         -> the human pad (neutral without a controller)
ap_fresh and not human_active -> your command (buttons masked by --allow-buttons)
otherwise                     -> the human pad (neutral without a controller)
```

- **The human always wins.** Touch a stick, a trigger or any button and control returns to you at once.
- **Stop sending and the console goes neutral** within 100 ms.
- **Throttle merge** (on by default, `--no-merge-gas` turns it off): a human pressing only R2 adds throttle on top
  of your command (`r2 = max(command, human)`, `l2 = 0`) instead of taking over.
- **Human stick deadzone** (`--human-deadzone`, default 2600) applies to the human stick values that are passed
  through. The takeover thresholds above always use the raw values.
- **No buttons by default.** Your program can move the sticks and triggers. It can press only the buttons you list
  with `--allow-buttons`.
- The console only receives a new state when the output changes, at most 120 times per second, and the last
  value is always sent. On exit rpbridge sends neutral and waits 250 ms before closing the session.

## Versioning

`version` changes only for incompatible layout changes. New flags and use of reserved fields keep version 1.
Readers must ignore flags they do not know.
