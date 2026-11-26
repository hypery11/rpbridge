// Keep-awake: after a long time without any gamepad input the PS5 goes to sleep (and Remote Play disconnects with it).
// When the state output to the PS5 has been neutral continuously for idle_ns (nobody operating, autopilot not sending either) -> send a very small left/right wiggle of the left stick:
// in a car = the front wheels twitch while stopped; on foot = a half step; in a menu = the cursor moves at most one item; no buttons are pressed.
// Any real input (human or autopilot) resets the timer and immediately cancels a wiggle in progress. Pure function; unit tests call it directly.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	uint64_t idle_ns;  /* continuous neutral time before a wiggle; 0 = disabled */
	uint64_t pulse_ns; /* duration in each direction */
	int16_t amp;       /* left-stick X amplitude */
} KeepaliveConfig;

typedef struct {
	uint64_t last_activity_ns;
	uint64_t pulse_t0; /* 0 = not wiggling */
	uint64_t count;    /* cumulative wiggle count */
} KeepaliveState;

void keepalive_init(KeepaliveState *s, uint64_t now);

/* Call once per arbitration tick. pad = arbitration result; when a wiggle is needed, rewrites pad in place and returns true.
 * If started is non-NULL, it is set to true when a wiggle starts on this tick (for logging). */
bool keepalive_step(KeepaliveState *s, const KeepaliveConfig *cfg, uint64_t now, rpb_pad_t *pad, bool *started);
