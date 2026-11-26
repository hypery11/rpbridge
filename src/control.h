// Control loop (dedicated thread): receive UDP commands -> arbitrate (>=250 Hz; actually 500 Hz + immediate evaluation when a command arrives)
// -> call apply only when the output changes (coalesced to <= 120 per second) -> send telemetry at ~100 Hz -> shared-memory heartbeat.
// run and selftest share the same code; only apply differs (send to the PS5 vs. log only).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "arbiter.h"
#include "rpb_protocol.h"
#include "keepalive.h"
#include "shm_ring.h"
#include "udp_io.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* Video stats (written by the video thread, read by the control thread). */
typedef struct {
	_Atomic uint32_t frames;          /* frames_decoded */
	_Atomic uint64_t last_frame_t_ns; /* t_capture_ns of the last frame */
	_Atomic uint32_t wh;              /* (width << 16) | height */
	_Atomic uint32_t fps_x100;        /* decode fps over the last 1 s, x 100 */
} VideoStats;

typedef void (*ControlApplyFn)(const rpb_pad_t *pad, ArbSource source, void *user);

typedef struct {
	uint16_t cmd_port;
	uint16_t telem_port;
	ArbConfig arb;
	bool use_gamepad;
	bool log_commands;              /* selftest: log received commands */
	double max_update_hz;           /* apply rate cap (default 120) */
	uint32_t tick_us;               /* arbitration period (default 2000 = 500 Hz) */
	uint32_t telem_period_us;       /* default 10000 = 100 Hz */
	ControlApplyFn apply;
	void *apply_user;
	atomic_bool *session_connected; /* -> TEL_SESSION */
	VideoStats *video;              /* may be NULL */
	ShmRing *ring;                  /* heartbeat target, may be NULL */
	KeepaliveConfig keepalive;      /* keep the PS5 awake (idle_ns = 0 disables) */
} ControlConfig;

typedef struct {
	ControlConfig cfg;
	pthread_t thread;
	bool running;
	atomic_bool stop;
	CmdReceiver rx;
	TelemSender tx;
	int kq;
	/* stats (internal to the control thread) */
	uint64_t apply_count;
	uint64_t cmd_count;
} Control;

/* Opens the UDP sockets and starts the thread; returns false if opening a port fails. */
bool control_start(Control *c, const ControlConfig *cfg);
/* Stops; before the thread exits it outputs the neutral state and sends one last telemetry packet. */
void control_stop(Control *c);

void video_stats_init(VideoStats *v);
