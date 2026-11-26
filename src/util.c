// rpbridge shared utilities.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "util.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void sleep_until_ns(uint64_t deadline_ns)
{
	for(;;)
	{
		uint64_t now = mono_ns();
		if(now >= deadline_ns)
			return;
		uint64_t d = deadline_ns - now;
		struct timespec ts = { (time_t)(d / NS_PER_S), (long)(d % NS_PER_S) };
		if(nanosleep(&ts, NULL) == 0)
			return;
		if(errno != EINTR)
			return;
	}
}

void sleep_ms(unsigned ms)
{
	sleep_until_ns(mono_ns() + (uint64_t)ms * NS_PER_MS);
}

void hex_encode(const uint8_t *buf, size_t len, char *out, bool upper)
{
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	for(size_t i = 0; i < len; i++)
	{
		out[2 * i] = digits[buf[i] >> 4];
		out[2 * i + 1] = digits[buf[i] & 0xf];
	}
	out[2 * len] = '\0';
}

static int nibble(char c)
{
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if(c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

bool hex_decode(const char *hex, uint8_t *out, size_t out_len)
{
	if(!hex || strlen(hex) != out_len * 2)
		return false;
	for(size_t i = 0; i < out_len; i++)
	{
		int h = nibble(hex[2 * i]), l = nibble(hex[2 * i + 1]);
		if(h < 0 || l < 0)
			return false;
		out[i] = (uint8_t)((h << 4) | l);
	}
	return true;
}

bool expand_home(const char *path, char *out, size_t out_size)
{
	if(path[0] == '~' && (path[1] == '/' || path[1] == '\0'))
	{
		const char *home = getenv("HOME");
		if(!home || !*home)
			return false;
		int n = snprintf(out, out_size, "%s%s", home, path + 1);
		return n > 0 && (size_t)n < out_size;
	}
	int n = snprintf(out, out_size, "%s", path);
	return n > 0 && (size_t)n < out_size;
}

bool mkdir_parents(const char *path, unsigned mode)
{
	char buf[PATH_MAX];
	if(snprintf(buf, sizeof(buf), "%s", path) >= (int)sizeof(buf))
		return false;
	char *slash = strrchr(buf, '/');
	if(!slash || slash == buf)
		return true;
	*slash = '\0';
	for(char *p = buf + 1; *p; p++)
	{
		if(*p != '/')
			continue;
		*p = '\0';
		if(mkdir(buf, (mode_t)mode) != 0 && errno != EEXIST)
			return false;
		*p = '/';
	}
	if(mkdir(buf, (mode_t)mode) != 0 && errno != EEXIST)
		return false;
	return true;
}

bool parse_u32(const char *s, uint32_t *out)
{
	if(!s || !*s)
		return false;
	errno = 0;
	char *end = NULL;
	unsigned long long v = strtoull(s, &end, 0);
	if(errno || !end || *end || v > 0xFFFFFFFFull || s[0] == '-')
		return false;
	*out = (uint32_t)v;
	return true;
}

bool parse_int_range(const char *s, long min, long max, long *out)
{
	if(!s || !*s)
		return false;
	errno = 0;
	char *end = NULL;
	long v = strtol(s, &end, 0);
	if(errno || !end || *end || v < min || v > max)
		return false;
	*out = v;
	return true;
}

bool parse_double(const char *s, double *out)
{
	if(!s || !*s)
		return false;
	errno = 0;
	char *end = NULL;
	double v = strtod(s, &end);
	if(errno || !end || *end)
		return false;
	*out = v;
	return true;
}
