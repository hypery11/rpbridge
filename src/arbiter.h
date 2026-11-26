// Arbitration: decides the gamepad state sent to the PS5 on every output tick. The rules follow the end of rpb_protocol.h verbatim:
//   human_active = gamepad present && (|lx|>8192 || |ly|>16384 || |rx|>8192 || |ry|>8192 || l2>30 || r2>30 || buttons!=0),
//                  held for 500 ms after the last activity
//   ap_fresh = last command has the AUTOPILOT flag set to 1 && command age <= 100 ms
//   if (ESTOP)                          -> output human (neutral if no gamepad)
//   else if (ap_fresh && !human_active) -> output command (buttons &= allowlist; default allowlist = 0)
//   else                                -> output human (neutral if no gamepad)
// Command age is measured from the time the bridge received the packet (same CLOCK_UPTIME_RAW clock).
// Extensions (also documented at the end of rpb_protocol.h):
//   - Human deadzone (human_deadzone): applied only to the human stick values being output (radial deadzone + rescaling); the override thresholds still use the raw values.
//     The in-game deadzone is set to 0 for the autopilot's fine steering; an untouched DualSense still drifts 1-6% -> the character walks and the camera turns on their own.
//   - Throttle merge (merge_gas): the autopilot command is valid and the human presses ONLY R2 (sticks, L2 and buttons untouched) -> not counted as an override:
//     the autopilot command is output, R2 takes the larger of the two, L2 is released (like openpilot/Tesla: pressing the accelerator speeds up, the autopilot keeps steering).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stdint.h>

#define ARB_STICK_X_THRESHOLD 8192
#define ARB_STICK_Y_THRESHOLD 16384
#define ARB_TRIGGER_THRESHOLD 30

typedef enum {
	ARB_SRC_NEUTRAL = 0,
	ARB_SRC_HUMAN = 1,
	ARB_SRC_AUTOPILOT = 2
} ArbSource;

typedef struct {
	uint32_t allow_buttons;   /* autopilot button allowlist (--allow-buttons, default 0) */
	uint32_t intercept_buttons; /* buttons on the physical gamepad that are NOT forwarded to the console (--intercept-buttons): used by controller programs as gestures,
	                               e.g. double-press Create (SHARE 0x2000) = engage autopilot; also not counted as a human override. Still reported in telemetry */
	uint64_t watchdog_ns;     /* default RPB_WATCHDOG_MS */
	uint64_t hold_ns;         /* human override hold time, RPB_OVERRIDE_HOLD_MS */
	int32_t human_deadzone;   /* radial deadzone for the human sticks (0 = not applied; --human-deadzone) */
	bool merge_gas;           /* throttle merge (--no-merge-gas turns it off) */
} ArbConfig;

typedef struct {
	bool human_seen;          /* there has been human activity at some point */
	uint64_t human_last_active_ns;
} ArbState;

typedef struct {
	uint64_t now_ns;
	bool gamepad_present;
	rpb_pad_t human;          /* physical gamepad (all 0 if no gamepad) */
	bool have_cmd;            /* whether any valid command has been received */
	uint16_t cmd_flags;
	rpb_pad_t cmd_pad;        /* pad values of the last command (buttons not masked) */
	uint64_t cmd_recv_ns;     /* receive time of the last command */
} ArbInput;

typedef struct {
	rpb_pad_t pad;            /* state to output */
	ArbSource source;
	bool human_active;        /* includes the 500 ms hold -> TEL_OVERRIDE */
	bool ap_fresh;
	bool watchdog;            /* last command requested AUTOPILOT but has timed out -> TEL_WATCHDOG */
	bool estop;               /* last command carries ESTOP -> TEL_ESTOP */
	bool gas_override;        /* human throttle merged onto the autopilot -> TEL_GAS_OVERRIDE */
} ArbOutput;

void arbiter_init(ArbState *st);
bool arbiter_pad_active(const rpb_pad_t *p);
void arbiter_deadzone(rpb_pad_t *p, int32_t dz);
void arbiter_step(ArbState *st, const ArbConfig *cfg, const ArbInput *in, ArbOutput *out);

const char *arb_source_name(ArbSource s);
bool pad_equal(const rpb_pad_t *a, const rpb_pad_t *b);
