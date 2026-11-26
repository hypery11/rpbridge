// Physical gamepad implementation (SDL2 API; Homebrew's sdl2-compat is SDL3 underneath).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "gamepad.h"

#include "log.h"
#include "util.h"

#include <chiaki/controller.h>

#include <CoreFoundation/CoreFoundation.h>
#include <SDL.h>

#include <pthread.h>
#include <string.h>

#define MAX_PADS 8

typedef struct {
	SDL_GameController *ctrl;
	SDL_JoystickID id;
} PadSlot;

static PadSlot g_pads[MAX_PADS];
static bool g_inited = false;
static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
static GamepadState g_state;

static const struct {
	SDL_GameControllerButton sdl;
	uint32_t chiaki;
} k_button_map[] = {
	{ SDL_CONTROLLER_BUTTON_A, CHIAKI_CONTROLLER_BUTTON_CROSS },
	{ SDL_CONTROLLER_BUTTON_B, CHIAKI_CONTROLLER_BUTTON_MOON },
	{ SDL_CONTROLLER_BUTTON_X, CHIAKI_CONTROLLER_BUTTON_BOX },
	{ SDL_CONTROLLER_BUTTON_Y, CHIAKI_CONTROLLER_BUTTON_PYRAMID },
	{ SDL_CONTROLLER_BUTTON_DPAD_LEFT, CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT },
	{ SDL_CONTROLLER_BUTTON_DPAD_RIGHT, CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT },
	{ SDL_CONTROLLER_BUTTON_DPAD_UP, CHIAKI_CONTROLLER_BUTTON_DPAD_UP },
	{ SDL_CONTROLLER_BUTTON_DPAD_DOWN, CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN },
	{ SDL_CONTROLLER_BUTTON_LEFTSHOULDER, CHIAKI_CONTROLLER_BUTTON_L1 },
	{ SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, CHIAKI_CONTROLLER_BUTTON_R1 },
	{ SDL_CONTROLLER_BUTTON_LEFTSTICK, CHIAKI_CONTROLLER_BUTTON_L3 },
	{ SDL_CONTROLLER_BUTTON_RIGHTSTICK, CHIAKI_CONTROLLER_BUTTON_R3 },
	{ SDL_CONTROLLER_BUTTON_START, CHIAKI_CONTROLLER_BUTTON_OPTIONS },
	{ SDL_CONTROLLER_BUTTON_BACK, CHIAKI_CONTROLLER_BUTTON_SHARE },
	{ SDL_CONTROLLER_BUTTON_GUIDE, CHIAKI_CONTROLLER_BUTTON_PS },
	{ SDL_CONTROLLER_BUTTON_TOUCHPAD, CHIAKI_CONTROLLER_BUTTON_TOUCHPAD },
	/* MISC1 (DualSense mic button, Xbox share button) and the back paddles do not map to any PS button, same as chiaki-ng */
};

static inline int16_t max_abs16(int16_t a, int16_t b)
{
	int32_t aa = a < 0 ? -(int32_t)a : a;
	int32_t bb = b < 0 ? -(int32_t)b : b;
	return aa >= bb ? a : b;
}

static void open_pad(int device_index)
{
	if(!SDL_IsGameController(device_index))
		return;
	SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(device_index);
	for(int i = 0; i < MAX_PADS; i++)
		if(g_pads[i].ctrl && g_pads[i].id == id)
			return; /* already open */
	for(int i = 0; i < MAX_PADS; i++)
	{
		if(g_pads[i].ctrl)
			continue;
		SDL_GameController *c = SDL_GameControllerOpen(device_index);
		if(!c)
		{
			LOGW("pad", "Cannot open gamepad #%d: %s", device_index, SDL_GetError());
			return;
		}
		g_pads[i].ctrl = c;
		g_pads[i].id = id;
		const char *name = SDL_GameControllerName(c);
		LOGI("pad", "Gamepad connected: %s (id %d)", name ? name : "?", (int)id);
		return;
	}
	LOGW("pad", "Too many gamepads; ignoring #%d", device_index);
}

static void close_pad(SDL_JoystickID id)
{
	for(int i = 0; i < MAX_PADS; i++)
	{
		if(g_pads[i].ctrl && g_pads[i].id == id)
		{
			LOGI("pad", "Gamepad removed (id %d)", (int)id);
			SDL_GameControllerClose(g_pads[i].ctrl);
			g_pads[i].ctrl = NULL;
			return;
		}
	}
}

bool gamepad_init(void)
{
	memset(g_pads, 0, sizeof(g_pads));
	memset(&g_state, 0, sizeof(g_state));
	SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");             /* rpbridge handles SIGINT/SIGTERM itself */
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); /* receive gamepad events even with no window / when not in the foreground */
	SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0"); /* map by position (same as chiaki-ng) */
	if(SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0)
	{
		LOGW("pad", "SDL_Init failed: %s (physical gamepads disabled)", SDL_GetError());
		return false;
	}
	SDL_version v;
	SDL_GetVersion(&v);
	g_inited = true;
	for(int i = 0; i < SDL_NumJoysticks(); i++)
		open_pad(i);
	int n = 0;
	for(int i = 0; i < MAX_PADS; i++)
		n += g_pads[i].ctrl != NULL;
	LOGI("pad", "SDL %d.%d.%d gamepad subsystem started, %d gamepad(s) connected", v.major, v.minor, v.patch, n);
	gamepad_pump();
	return true;
}

void gamepad_pump(void)
{
	if(!g_inited)
		return;
	/* GameController.framework delivers hotplug notifications through the main thread's run loop; a CLI program has no NSApplication, so run it here while we are at it */
	CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);

	SDL_Event ev;
	while(SDL_PollEvent(&ev))
	{
		switch(ev.type)
		{
			case SDL_CONTROLLERDEVICEADDED:
				open_pad(ev.cdevice.which);
				break;
			case SDL_CONTROLLERDEVICEREMOVED:
				close_pad(ev.cdevice.which);
				break;
			default:
				break;
		}
	}

	GamepadState s;
	memset(&s, 0, sizeof(s));
	for(int i = 0; i < MAX_PADS; i++)
	{
		SDL_GameController *c = g_pads[i].ctrl;
		if(!c)
			continue;
		if(!SDL_GameControllerGetAttached(c))
			continue;
		s.count++;
		uint32_t buttons = 0;
		for(size_t b = 0; b < sizeof(k_button_map) / sizeof(k_button_map[0]); b++)
			if(SDL_GameControllerGetButton(c, k_button_map[b].sdl))
				buttons |= k_button_map[b].chiaki;
		/* SDL axes are already int16; triggers 0..32767 -> 0..255 (>> 7, same as chiaki-ng) */
		int16_t lx = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
		int16_t ly = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
		int16_t rx = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTX);
		int16_t ry = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY);
		int32_t tl = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
		int32_t tr = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
		uint8_t l2 = (uint8_t)((tl < 0 ? 0 : tl) >> 7);
		uint8_t r2 = (uint8_t)((tr < 0 ? 0 : tr) >> 7);

		s.pad.buttons |= buttons;
		s.pad.lx = max_abs16(s.pad.lx, lx);
		s.pad.ly = max_abs16(s.pad.ly, ly);
		s.pad.rx = max_abs16(s.pad.rx, rx);
		s.pad.ry = max_abs16(s.pad.ry, ry);
		if(l2 > s.pad.l2) s.pad.l2 = l2;
		if(r2 > s.pad.r2) s.pad.r2 = r2;
	}
	s.present = s.count > 0;
	s.t_ns = mono_ns();

	pthread_mutex_lock(&g_mutex);
	g_state = s;
	pthread_mutex_unlock(&g_mutex);
}

void gamepad_shutdown(void)
{
	if(!g_inited)
		return;
	for(int i = 0; i < MAX_PADS; i++)
	{
		if(g_pads[i].ctrl)
			SDL_GameControllerClose(g_pads[i].ctrl);
		g_pads[i].ctrl = NULL;
	}
	pthread_mutex_lock(&g_mutex);
	memset(&g_state, 0, sizeof(g_state));
	pthread_mutex_unlock(&g_mutex);
	SDL_Quit();
	g_inited = false;
}

void gamepad_snapshot(GamepadState *out)
{
	pthread_mutex_lock(&g_mutex);
	*out = g_state;
	pthread_mutex_unlock(&g_mutex);
}
