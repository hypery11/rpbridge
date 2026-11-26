// Subcommand entry points and shared discovery helpers.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "registration.h"

#include <chiaki/log.h>

#include <stdbool.h>
#include <stdint.h>

int cmd_discover(int argc, char **argv);
int cmd_register(int argc, char **argv);
int cmd_wake(int argc, char **argv);
int cmd_run(int argc, char **argv);
int cmd_selftest(int argc, char **argv);
int cmd_decodetest(int argc, char **argv);

typedef struct {
	char addr[64];
	int state;                 /* ChiakiDiscoveryHostState */
	bool ps5;
	char host_type[16];
	char host_name[64];
	char host_id[32];
	char system_version[32];
	char protocol_version[16];
	uint16_t request_port;
	char running_app_titleid[32];
	char running_app_name[128];
} DiscoveredHost;

/* Sends SRCH (discovery packets only). Broadcasts when host == NULL (255.255.255.255 + each interface's broadcast address).
 * Collects responses within timeout_s seconds (with stop_on_first, returns on the first one). Returns the number of hosts, -1 = network error. */
int discovery_probe(ChiakiLog *log, const char *host, double timeout_s, DiscoveredHost *out, int max, bool stop_on_first);

const char *discovery_state_name(int state);

/* Sends the wake packet; if wait_s > 0, waits for the host to report ready. Returns 0 on success. */
int rp_wake_host(ChiakiLog *log, const Registration *reg, const char *host, double wait_s);

/* Shared: SIGINT/SIGTERM -> g_stop_requested = 1 */
extern volatile int g_stop_requested;
void install_signal_handlers(void);
