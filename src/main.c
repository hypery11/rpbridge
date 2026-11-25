// rpbridge：無頭 PS5 Remote Play 用戶端（libchiaki），為本機程式（例如 openpilot-gta6 的駕駛堆疊）提供
// 影像（共享記憶體 NV12）與手把輸出（UDP 指令 → 仲裁 → PS5）。協定見 include/rpb_protocol.h。
// 授權：AGPL-3.0（因連結 chiaki-ng 的 libchiaki，LicenseRef-AGPL-3.0-only-OpenSSL）。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"
#include "log.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

volatile int g_stop_requested = 0;

static void on_signal(int sig)
{
	(void)sig;
	if(g_stop_requested)
	{
		/* 第二次 Ctrl-C：主迴圈可能卡住，直接結束（輸出中立已在第一次處理中） */
		static const char msg[] = "\nSecond interrupt received, exiting now\n";
		ssize_t r = write(2, msg, sizeof(msg) - 1);
		(void)r;
		_exit(130);
	}
	g_stop_requested = 1;
}

void install_signal_handlers(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
}

static void usage(void)
{
	fprintf(stderr,
		"rpbridge " RPBRIDGE_VERSION " (libchiaki " RPBRIDGE_CHIAKI_VERSION ") - headless PS5 Remote Play client\n"
		"\n"
		"Usage: rpbridge <command> [options]  (add --help to any command for details)\n"
		"  discover   Find PS5/PS4 consoles on the LAN (state, name, host-id, firmware)\n"
		"  register   Register a PS5 with its 8-digit PIN and your PSN account ID, saved as JSON (0600)\n"
		"  wake       Send a wake-up packet\n"
		"  run        Remote Play session: video -> shared memory, UDP commands/physical gamepad -> PS5\n"
		"  selftest   End-to-end test without a PS5 (synthetic frames + the same UDP/arbitration code)\n"
		"  decodetest Decode test without a PS5 (H.264/H.265 file -> VideoToolbox -> NV12 -> shared memory)\n"
		"\n"
		"License: AGPL-3.0 (links chiaki-ng's libchiaki).\n");
}

int main(int argc, char **argv)
{
	if(argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "help"))
	{
		usage();
		return argc < 2 ? 2 : 0;
	}
	if(!strcmp(argv[1], "--version") || !strcmp(argv[1], "version"))
	{
		printf("rpbridge %s (libchiaki %s)\n", RPBRIDGE_VERSION, RPBRIDGE_CHIAKI_VERSION);
		return 0;
	}
	const char *cmd = argv[1];
	int sub_argc = argc - 1;
	char **sub_argv = argv + 1;
	if(!strcmp(cmd, "discover"))
		return cmd_discover(sub_argc, sub_argv);
	if(!strcmp(cmd, "register"))
		return cmd_register(sub_argc, sub_argv);
	if(!strcmp(cmd, "wake"))
		return cmd_wake(sub_argc, sub_argv);
	if(!strcmp(cmd, "run"))
		return cmd_run(sub_argc, sub_argv);
	if(!strcmp(cmd, "selftest"))
		return cmd_selftest(sub_argc, sub_argv);
	if(!strcmp(cmd, "decodetest"))
		return cmd_decodetest(sub_argc, sub_argv);
	fprintf(stderr, "Unknown command: %s\n\n", cmd);
	usage();
	return 2;
}
