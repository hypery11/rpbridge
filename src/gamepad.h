// Physical gamepads (DualSense/Xbox/...): SDL2 GameController; initialization and event pumping must happen on the main thread only.
// The control thread reads the latest state via gamepad_snapshot() (mutex-protected).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	bool present;       /* at least one gamepad */
	int count;
	rpb_pad_t pad;      /* all gamepads merged (buttons OR'd, triggers take the max, sticks take the one with the larger absolute value; same as chiaki_controller_state_or) */
	uint64_t t_ns;      /* last update time */
} GamepadState;

/* Call on the main thread. Returns false on failure (e.g. SDL cannot be initialized); after that, snapshot always reports "no gamepad". */
bool gamepad_init(void);
/* Call on the main thread: processes SDL events (hotplug) and updates the shared state. */
void gamepad_pump(void);
void gamepad_shutdown(void);

/* Callable from any thread. Returns present = false when not initialized. */
void gamepad_snapshot(GamepadState *out);
