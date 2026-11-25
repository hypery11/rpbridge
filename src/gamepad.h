// 實體手把（DualSense／Xbox…）：SDL2 GameController，只能在主執行緒初始化與 pump 事件。
// 控制執行緒透過 gamepad_snapshot() 讀取最新狀態（有 mutex 保護）。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	bool present;       /* 至少一支手把 */
	int count;
	rpb_pad_t pad;      /* 所有手把合併（buttons OR、扳機取大、搖桿取絕對值大者；同 chiaki_controller_state_or） */
	uint64_t t_ns;      /* 最後更新時間 */
} GamepadState;

/* 主執行緒呼叫。失敗時（例如 SDL 無法初始化）回傳 false，之後 snapshot 一律回傳「無手把」。 */
bool gamepad_init(void);
/* 主執行緒呼叫：處理 SDL 事件（插拔）並更新共享狀態。 */
void gamepad_pump(void);
void gamepad_shutdown(void);

/* 任何執行緒皆可呼叫。未初始化時回傳 present = false。 */
void gamepad_snapshot(GamepadState *out);
