// 子命令進入點與共用的 discovery 工具。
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

/* 送 SRCH（只有 discovery 封包）。host == NULL 時廣播（255.255.255.255 + 各網卡廣播位址）。
 * 收集 timeout_s 秒內的回應（stop_on_first 時收到第一個就返回）。回傳主機數，-1 = 網路錯誤。 */
int discovery_probe(ChiakiLog *log, const char *host, double timeout_s, DiscoveredHost *out, int max, bool stop_on_first);

const char *discovery_state_name(int state);

/* 送喚醒封包；wait_s > 0 時等主機回報 ready。成功回傳 0。 */
int rp_wake_host(ChiakiLog *log, const Registration *reg, const char *host, double wait_s);

/* 共用：SIGINT/SIGTERM → g_stop_requested = 1 */
extern volatile int g_stop_requested;
void install_signal_handlers(void);
