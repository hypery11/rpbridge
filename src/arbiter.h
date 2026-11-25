// 仲裁：決定每個輸出 tick 要送到 PS5 的手把狀態。規則逐字照 rpb_protocol.h 末段：
//   human_active = 有手把 && (|lx|>8192 || |ly|>16384 || |rx|>8192 || |ry|>8192 || l2>30 || r2>30 || buttons!=0)，
//                  並在最後一次活動後保持 500 ms
//   ap_fresh = 最後指令的 AUTOPILOT 旗標為 1 && 指令年齡 <= 100 ms
//   if (ESTOP)                          → 輸出 human（無手把則中立）
//   else if (ap_fresh && !human_active) → 輸出指令（buttons &= 白名單；預設白名單 = 0）
//   else                                → 輸出 human（無手把則中立）
// 指令年齡以 bridge 收到封包的時間（同一個 CLOCK_UPTIME_RAW）計算。
// 擴充（rpb_protocol.h 末段同步說明）：
//   - 人類死區（human_deadzone）：只套在要輸出的人類搖桿上（徑向死區＋重新縮放），接管門檻仍看原始值。
//     遊戲內死區設 0 是給自動駕駛的細微轉向用；DualSense 放著不動也有 1–6% 的漂移 → 主角自己走、鏡頭自己轉。
//   - 油門疊加（merge_gas）：自動駕駛有效、人類「只」踩 R2（搖桿、L2、按鈕都沒動）→ 不算接管：
//     輸出自動駕駛的指令，R2 取兩者較大、L2 放掉（像 openpilot／特斯拉：踩油門加速，方向盤仍由自動駕駛控制）。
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
	uint32_t allow_buttons;   /* 自動駕駛按鈕白名單（--allow-buttons，預設 0） */
	uint32_t intercept_buttons; /* 實體手把上「不傳給主機」的按鈕（--intercept-buttons）：給 opbridge 當手勢用，
	                               例如 Create（SHARE 0x2000）按兩下 = 開啟自動駕駛；也不算人類接管。遙測照樣回報 */
	uint64_t watchdog_ns;     /* 預設 RPB_WATCHDOG_MS */
	uint64_t hold_ns;         /* 人類接管保持時間，RPB_OVERRIDE_HOLD_MS */
	int32_t human_deadzone;   /* 人類搖桿的徑向死區（0 = 不套；--human-deadzone） */
	bool merge_gas;           /* 油門疊加（--no-merge-gas 關掉） */
} ArbConfig;

typedef struct {
	bool human_seen;          /* 曾經有過人類活動 */
	uint64_t human_last_active_ns;
} ArbState;

typedef struct {
	uint64_t now_ns;
	bool gamepad_present;
	rpb_pad_t human;          /* 實體手把（無手把則全 0） */
	bool have_cmd;            /* 是否收過任何有效指令 */
	uint16_t cmd_flags;
	rpb_pad_t cmd_pad;        /* 最後指令的手把值（buttons 未遮罩） */
	uint64_t cmd_recv_ns;     /* 最後指令的接收時間 */
} ArbInput;

typedef struct {
	rpb_pad_t pad;            /* 要輸出的狀態 */
	ArbSource source;
	bool human_active;        /* 含 500 ms 保持 → TEL_OVERRIDE */
	bool ap_fresh;
	bool watchdog;            /* 最後指令要求 AUTOPILOT 但已逾時 → TEL_WATCHDOG */
	bool estop;               /* 最後指令帶 ESTOP → TEL_ESTOP */
	bool gas_override;        /* 人類的油門疊加在自動駕駛上 → TEL_GAS_OVERRIDE */
} ArbOutput;

void arbiter_init(ArbState *st);
bool arbiter_pad_active(const rpb_pad_t *p);
void arbiter_deadzone(rpb_pad_t *p, int32_t dz);
void arbiter_step(ArbState *st, const ArbConfig *cfg, const ArbInput *in, ArbOutput *out);

const char *arb_source_name(ArbSource s);
bool pad_equal(const rpb_pad_t *a, const rpb_pad_t *b);
