// rpbridge 日誌：一律寫到 stderr，每行帶本地時間戳記（毫秒）。執行緒安全。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/log.h>

#include <stdarg.h>

typedef enum {
	RP_LOG_ERROR = 0,
	RP_LOG_WARN = 1,
	RP_LOG_INFO = 2,
	RP_LOG_DEBUG = 3, /* -v */
	RP_LOG_TRACE = 4  /* -vv */
} RpLogLevel;

/* verbosity：0 = 一般，1 = -v，2 = -vv */
void rp_log_set_verbosity(int verbosity);
int rp_log_verbosity(void);

void rp_log(RpLogLevel level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void rp_logv(RpLogLevel level, const char *tag, const char *fmt, va_list ap);

#define LOGE(tag, ...) rp_log(RP_LOG_ERROR, tag, __VA_ARGS__)
#define LOGW(tag, ...) rp_log(RP_LOG_WARN, tag, __VA_ARGS__)
#define LOGI(tag, ...) rp_log(RP_LOG_INFO, tag, __VA_ARGS__)
#define LOGD(tag, ...) rp_log(RP_LOG_DEBUG, tag, __VA_ARGS__)
#define LOGT(tag, ...) rp_log(RP_LOG_TRACE, tag, __VA_ARGS__)

/* 建立一個轉送到 rp_log 的 ChiakiLog（等級依 verbosity 決定）。 */
void rp_chiaki_log_init(ChiakiLog *log);
