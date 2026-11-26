// rpbridge logging implementation.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "log.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int g_verbosity = 0;
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;

void rp_log_set_verbosity(int verbosity)
{
	g_verbosity = verbosity;
}

int rp_log_verbosity(void)
{
	return g_verbosity;
}

static char level_char(RpLogLevel level)
{
	switch(level)
	{
		case RP_LOG_ERROR: return 'E';
		case RP_LOG_WARN: return 'W';
		case RP_LOG_INFO: return 'I';
		case RP_LOG_DEBUG: return 'D';
		default: return 'T';
	}
}

void rp_logv(RpLogLevel level, const char *tag, const char *fmt, va_list ap)
{
	if((int)level > RP_LOG_INFO + g_verbosity)
		return;

	struct timeval tv;
	gettimeofday(&tv, NULL);
	struct tm tm;
	localtime_r(&tv.tv_sec, &tm);

	char line[2048];
	int n = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d.%03d %c [%s] ",
			tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
			(int)(tv.tv_usec / 1000), level_char(level), tag ? tag : "-");
	if(n < 0)
		return;
	if((size_t)n < sizeof(line))
	{
		int m = vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
		if(m > 0)
			n += m;
	}
	if((size_t)n >= sizeof(line) - 1)
		n = (int)sizeof(line) - 2;
	/* strip extra trailing newlines from the message, then append one */
	while(n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
		n--;
	line[n++] = '\n';

	pthread_mutex_lock(&g_log_mutex);
	ssize_t off = 0;
	while(off < n)
	{
		ssize_t w = write(STDERR_FILENO, line + off, (size_t)(n - off));
		if(w <= 0)
			break;
		off += w;
	}
	pthread_mutex_unlock(&g_log_mutex);
}

void rp_log(RpLogLevel level, const char *tag, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	rp_logv(level, tag, fmt, ap);
	va_end(ap);
}

static void chiaki_log_cb(ChiakiLogLevel level, const char *msg, void *user)
{
	(void)user;
	RpLogLevel l;
	switch(level)
	{
		case CHIAKI_LOG_ERROR: l = RP_LOG_ERROR; break;
		case CHIAKI_LOG_WARNING: l = RP_LOG_WARN; break;
		case CHIAKI_LOG_INFO: l = RP_LOG_INFO; break;
		case CHIAKI_LOG_DEBUG: l = RP_LOG_DEBUG; break;
		default: l = RP_LOG_TRACE; break; /* VERBOSE (including packet hexdumps) is shown only with -vv */
	}
	rp_log(l, "chiaki", "%s", msg);
}

void rp_chiaki_log_init(ChiakiLog *log)
{
	uint32_t mask = CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO;
	if(g_verbosity >= 1)
		mask |= CHIAKI_LOG_DEBUG;
	if(g_verbosity >= 2)
		mask |= CHIAKI_LOG_VERBOSE;
	chiaki_log_init(log, mask, chiaki_log_cb, NULL);
}
