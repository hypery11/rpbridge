// 控制迴圈（獨立執行緒）：收 UDP 指令 → 仲裁（≥250 Hz，實際 500 Hz + 收到指令立即評估）
// → 輸出變化時才呼叫 apply（合併到 ≤ 120 次/秒）→ 約 100 Hz 送遙測 → 共享記憶體心跳。
// run 與 selftest 共用同一份程式碼，只有 apply（送到 PS5 或只記錄）不同。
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

/* 影像統計（video 執行緒寫、控制執行緒讀）。 */
typedef struct {
	_Atomic uint32_t frames;          /* frames_decoded */
	_Atomic uint64_t last_frame_t_ns; /* 最後一張影格的 t_capture_ns */
	_Atomic uint32_t wh;              /* (width << 16) | height */
	_Atomic uint32_t fps_x100;        /* 最近 1 秒的解碼 fps × 100 */
} VideoStats;

typedef void (*ControlApplyFn)(const rpb_pad_t *pad, ArbSource source, void *user);

typedef struct {
	uint16_t cmd_port;
	uint16_t telem_port;
	ArbConfig arb;
	bool use_gamepad;
	bool log_commands;              /* selftest：記錄收到的指令 */
	double max_update_hz;           /* apply 上限（預設 120） */
	uint32_t tick_us;               /* 仲裁週期（預設 2000 = 500 Hz） */
	uint32_t telem_period_us;       /* 預設 10000 = 100 Hz */
	ControlApplyFn apply;
	void *apply_user;
	atomic_bool *session_connected; /* → TEL_SESSION */
	VideoStats *video;              /* 可為 NULL */
	ShmRing *ring;                  /* 心跳目標，可為 NULL */
	KeepaliveConfig keepalive;      /* 保持 PS5 喚醒（idle_ns = 0 關閉） */
} ControlConfig;

typedef struct {
	ControlConfig cfg;
	pthread_t thread;
	bool running;
	atomic_bool stop;
	CmdReceiver rx;
	TelemSender tx;
	int kq;
	/* 統計（控制執行緒內部） */
	uint64_t apply_count;
	uint64_t cmd_count;
} Control;

/* 開 UDP、啟動執行緒；開埠失敗回傳 false。 */
bool control_start(Control *c, const ControlConfig *cfg);
/* 停止：執行緒結束前會輸出中立狀態並送出最後一筆遙測。 */
void control_stop(Control *c);

void video_stats_init(VideoStats *v);
