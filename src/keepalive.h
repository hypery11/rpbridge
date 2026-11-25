// 保持喚醒：PS5 長時間沒有任何手把輸入會進入休眠（Remote Play 跟著斷線）。
// 輸出到 PS5 的狀態連續 idle_ns 都是中立（沒人操作、自動駕駛也沒在送）→ 送一個很小的左搖桿左右擺動：
// 車上 = 停著時前輪擺一下、步行 = 挪半步、選單 = 游標最多移一格；不按任何按鈕。
// 任何真實輸入（人類或自動駕駛）都會重設計時，並立刻取消進行中的擺動。純函式，單元測試直接呼叫。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	uint64_t idle_ns;  /* 連續中立多久就擺一下；0 = 關閉 */
	uint64_t pulse_ns; /* 每個方向持續多久 */
	int16_t amp;       /* 左搖桿 X 幅度 */
} KeepaliveConfig;

typedef struct {
	uint64_t last_activity_ns;
	uint64_t pulse_t0; /* 0 = 沒有在擺 */
	uint64_t count;    /* 累計擺動次數 */
} KeepaliveState;

void keepalive_init(KeepaliveState *s, uint64_t now);

/* 每個仲裁 tick 呼叫一次。pad = 仲裁結果；需要擺動時就地改寫 pad 並回傳 true。
 * started 非 NULL 時，這個 tick 剛開始一次擺動會設為 true（給日誌用）。 */
bool keepalive_step(KeepaliveState *s, const KeepaliveConfig *cfg, uint64_t now, rpb_pad_t *pad, bool *started);
