// rpbridge local protocol (C side). Must stay in sync with the Python client's protocol.py.
// All integers are little-endian; all timestamps are CLOCK_UPTIME_RAW nanoseconds
// (clock_gettime_nsec_np(CLOCK_UPTIME_RAW), equivalent to Python's time.monotonic_ns() on macOS).
#pragma once
#include <stdint.h>

#define RPB_PROTOCOL_VERSION 1

/* ---------------- Shared-memory frame ring (bridge/sim writes -> Python reads) ---------------- */
#define RPB_SHM_DEFAULT_NAME "/rpb_frames" /* the Python side uses the name "rpb_frames" (no leading slash) */
#define RPB_SHM_MAGIC 0x46425052u          /* "RPBF" */
#define RPB_SHM_HEADER_SIZE 128
#define RPB_SHM_SLOT_HEADER_SIZE 64
#define RPB_SHM_DEFAULT_SLOTS 4
#define RPB_SHM_DEFAULT_MAX_W 1920
#define RPB_SHM_DEFAULT_MAX_H 1080
#define RPB_SHM_FLAG_WRITER_ALIVE 1u

enum { RPB_FMT_NV12 = 1, RPB_FMT_BGR24 = 2 };

/* Slot header flags */
#define RPB_SLOT_FLAG_DUPLICATE 1u /* content identical to the previous frame (duplicate frames when a 30 fps game is streamed at 60 fps) */

typedef struct __attribute__((packed)) {
	uint32_t magic;               /* RPB_SHM_MAGIC */
	uint16_t version;             /* RPB_PROTOCOL_VERSION */
	uint16_t header_size;         /* 128 */
	uint32_t slot_count;          /* default 4 */
	uint32_t slot_stride;         /* distance from one slot to the next (including the 64-byte slot header), a multiple of 4096 */
	uint32_t max_width;
	uint32_t max_height;
	uint32_t writer_pid;
	uint32_t flags;               /* bit0 = writer alive */
	uint64_t latest_seq;          /* sequence number of the most recent fully written frame; 0 = no frame yet (offset 32) */
	uint64_t writer_heartbeat_ns; /* updated by the writer at least every 100 ms (offset 40) */
	char source[16];              /* "remoteplay", "sim", ...; NUL-terminated */
	uint8_t reserved[64];
} rpb_shm_header_t; /* 128 bytes */

/* Slot i starts at RPB_SHM_HEADER_SIZE + i * slot_stride; image data starts at slot start + 64.
 * NV12: Y plane of stride_y*height bytes, immediately followed by the UV plane of stride_uv*(height/2) bytes.
 * v1 requires tight packing: stride_y == stride_uv == width (for BGR24, stride_y == width*3). */
typedef struct __attribute__((packed)) {
	uint64_t seq;          /* 0 while being written; set last, after all data is written (release) */
	uint64_t t_capture_ns; /* time the frame became available (decode finished) */
	uint64_t t_source_ns;  /* time this image content first appeared (rpbridge: duplicate frames carry over the previous frame's value; simulator: game render time; 0 if unknown) */
	uint32_t width;
	uint32_t height;
	uint32_t format;       /* RPB_FMT_* */
	uint32_t stride_y;
	uint32_t stride_uv;
	uint32_t data_size;
	uint32_t frame_index;  /* stream frame counter */
	uint32_t flags;
	uint8_t reserved[8];
} rpb_slot_header_t; /* 64 bytes */

/* Write sequence (seqlock):
 *   n = latest_seq + 1; slot = n % slot_count;
 *   slot.seq = 0 -> write data and fields -> release barrier -> slot.seq = n -> header.latest_seq = n
 * Read sequence: L = latest_seq; slot = L % slot_count; read slot.seq, must == L; copy data;
 *   re-read slot.seq, must still == L, otherwise retry. */

/* ---------------- UDP: commands (Python -> bridge/sim) ---------------- */
#define RPB_CMD_PORT 47001
#define RPB_TELEM_PORT 47002
#define RPB_CMD_MAGIC 0x43425052u   /* "RPBC" */
#define RPB_TELEM_MAGIC 0x54425052u /* "RPBT" */

enum {
	RPB_CMD_AUTOPILOT = 1u << 0, /* this packet's stick/trigger values are to be output to the PS5 */
	RPB_CMD_ESTOP = 1u << 1,     /* emergency stop: autopilot values are not output; only human input passes through (neutral if no gamepad) */
};

typedef struct __attribute__((packed)) {
	uint32_t magic;     /* RPB_CMD_MAGIC */
	uint16_t version;
	uint16_t flags;     /* RPB_CMD_* */
	uint32_t seq;
	uint64_t t_send_ns;
	uint32_t buttons;   /* ChiakiControllerButton bitmask (the bridge applies an allowlist) */
	int16_t lx, ly, rx, ry; /* -32768..32767; negative x = left, negative y = up (same as SDL/chiaki) */
	uint8_t l2, r2;     /* 0..255 */
	uint16_t reserved;
} rpb_cmd_t; /* 36 bytes */

/* ---------------- UDP: telemetry (bridge/sim -> Python, ~100 Hz) ---------------- */
enum {
	RPB_TEL_SESSION = 1u << 0,   /* Remote Play session connected (sim also sets it) */
	RPB_TEL_GAMEPAD = 1u << 1,   /* a physical gamepad is connected to the Mac */
	RPB_TEL_OVERRIDE = 1u << 2,  /* human override in effect (includes the 500 ms hold) */
	RPB_TEL_WATCHDOG = 1u << 3,  /* autopilot command timed out (>100 ms) -> output human/neutral instead */
	RPB_TEL_AP_OUTPUT = 1u << 4, /* the output currently sent to the PS5 is the autopilot command */
	RPB_TEL_ESTOP = 1u << 5,     /* ESTOP received */
	RPB_TEL_GAS_OVERRIDE = 1u << 6, /* human is pressing only the throttle, merged onto the autopilot command (not counted as an override) */
};

typedef struct __attribute__((packed)) {
	uint32_t buttons;
	int16_t lx, ly, rx, ry;
	uint8_t l2, r2;
	uint16_t reserved;
} rpb_pad_t; /* 16 bytes */

typedef struct __attribute__((packed)) {
	uint32_t magic;           /* RPB_TELEM_MAGIC */
	uint16_t version;
	uint16_t flags;           /* RPB_TEL_* */
	uint32_t seq;
	uint64_t t_ns;
	uint32_t last_cmd_seq;    /* seq of the last command received */
	uint32_t last_cmd_age_us; /* 0xFFFFFFFF = never received */
	rpb_pad_t human;          /* physical gamepad state (all 0 if no gamepad) */
	rpb_pad_t output;         /* state actually sent to the PS5 */
	uint32_t frames_decoded;
	uint64_t last_frame_t_ns;
	uint16_t video_width, video_height;
	uint16_t decode_fps_x100;
	uint16_t reserved;
} rpb_telem_t; /* 80 bytes */

/* Bridge arbitration rules (every output tick):
 *   human_active = gamepad present && (|lx|>8192 || |ly|>16384 || |rx|>8192 || |ry|>8192 || l2>30 || r2>30 || buttons!=0),
 *                  held for 500 ms after the last activity
 *   ap_fresh = last command has the AUTOPILOT flag set to 1 && command age <= 100 ms
 *   if (ESTOP)                          -> output human (neutral if no gamepad)
 *   else if (ap_fresh && !human_active) -> output command (buttons &= allowlist; default allowlist = 0)
 *   else                                -> output human (neutral if no gamepad)
 * Extensions (src/arbiter.h):
 *   - the human stick values that are output get a radial deadzone (--human-deadzone, default 2600; the override thresholds still use the raw values)
 *   - throttle merge (on by default, --no-merge-gas turns it off): ap_fresh and the human presses only R2 (everything else within thresholds) -> not human_active;
 *     output the command but with r2 = max(command, human), l2 = 0; telemetry sets RPB_TEL_GAS_OVERRIDE
 */

#define RPB_WATCHDOG_MS 100
#define RPB_OVERRIDE_HOLD_MS 500
