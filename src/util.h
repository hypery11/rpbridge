// rpbridge shared utilities: time, hex, paths, number parsing.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <time.h>

/* Monotonic clock (nanoseconds). Same as Python's time.monotonic_ns() (both are mach_absolute_time on macOS). */
static inline uint64_t mono_ns(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

#define NS_PER_MS 1000000ull
#define NS_PER_S 1000000000ull

/* Sleeps until the given monotonic time point (CLOCK_UPTIME_RAW nanoseconds); returns immediately if it has already passed. */
void sleep_until_ns(uint64_t deadline_ns);
void sleep_ms(unsigned ms);

/* Encodes buf as a hex string, uppercase if upper is true (out needs 2*len+1). */
void hex_encode(const uint8_t *buf, size_t len, char *out, bool upper);
/* Parses a hex string; its length must be exactly 2*out_len. Returns true on success. */
bool hex_decode(const char *hex, uint8_t *out, size_t out_len);

/* Expands a leading "~/"; the result is written to out. */
bool expand_home(const char *path, char *out, size_t out_size);
/* Creates the parent directories of path (mkdir -p, permissions mode). */
bool mkdir_parents(const char *path, unsigned mode);

/* Number parsing (accepts a 0x prefix); returns false on failure. */
bool parse_u32(const char *s, uint32_t *out);
bool parse_int_range(const char *s, long min, long max, long *out);
bool parse_double(const char *s, double *out);

/* Default registration file path */
#define RP_DEFAULT_REG_PATH "~/.config/rpbridge/ps5_registration.json"
