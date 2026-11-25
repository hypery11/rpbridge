// rpbridge 共用小工具：時間、十六進位、路徑、數字解析。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <time.h>

/* 單調時鐘（奈秒）。與 Python 的 time.monotonic_ns() 相同（macOS 上皆為 mach_absolute_time）。 */
static inline uint64_t mono_ns(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

#define NS_PER_MS 1000000ull
#define NS_PER_S 1000000000ull

/* 睡到指定的單調時間點（CLOCK_UPTIME_RAW 奈秒）；已過期則立即返回。 */
void sleep_until_ns(uint64_t deadline_ns);
void sleep_ms(unsigned ms);

/* 把 buf 編成大寫十六進位字串（out 需 2*len+1）。 */
void hex_encode(const uint8_t *buf, size_t len, char *out, bool upper);
/* 解析十六進位字串；長度必須剛好是 2*out_len。成功回傳 true。 */
bool hex_decode(const char *hex, uint8_t *out, size_t out_len);

/* 展開開頭的 "~/"；結果寫入 out。 */
bool expand_home(const char *path, char *out, size_t out_size);
/* 建立 path 的上層目錄（mkdir -p，權限 mode）。 */
bool mkdir_parents(const char *path, unsigned mode);

/* 數字解析（接受 0x 前綴）；失敗回傳 false。 */
bool parse_u32(const char *s, uint32_t *out);
bool parse_int_range(const char *s, long min, long max, long *out);
bool parse_double(const char *s, double *out);

/* 預設註冊檔路徑 */
#define RP_DEFAULT_REG_PATH "~/.config/rpbridge/ps5_registration.json"
