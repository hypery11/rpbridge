// 內容指紋：判斷剛解碼的畫面是不是「重複內容」，並給出內容首次出現的時間（t_source_ns）。
// 用途：30 fps 遊戲以 60 fps 串流時，每張遊戲畫面會被編碼兩次；光流測速要用內容真正更新的時間，
// 不能用解碼時間。純函式、不依賴 FFmpeg／chiaki，單元測試直接呼叫。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CONTENT_FP_W 96
#define CONTENT_FP_H 54
#define CONTENT_FP_DUP_MEAN_X10 6 /* 指紋平均絕對差 < 0.6 → 重複 */

typedef struct {
	uint8_t ref[CONTENT_FP_W * CONTENT_FP_H]; /* 目前這段內容「第一張」的指紋（參考） */
	bool valid;
	uint64_t content_t_ns; /* 目前這段內容首次出現的時間 */
	uint64_t dup_total;
} ContentFp;

/* 對 Y 平面（緊密排列，stride = w）稀疏取樣，跟參考指紋比平均絕對差：
 *   小於門檻 → 重複內容：回傳 true，*t_source = 參考內容的時間；參考不更新
 *   否則     → 新內容：  回傳 false，*t_source = t_cap；參考換成這張
 * 跟參考比（而不是跟上一張比），所以每張只變一點點的畫面（PS5 選單淡入淡出、低速行車）
 * 會累積到超過門檻就算新內容，不會整段被當成重複。 */
bool content_fp_update(ContentFp *c, const uint8_t *y, int w, int h, uint64_t t_cap, uint64_t *t_source);
