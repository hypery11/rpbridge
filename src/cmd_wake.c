// rpbridge wake: send the PS5 a wake-up packet (WAKEUP, discovery port 9302) using the regist key from the registration file.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"

#include "log.h"
#include "registration.h"
#include "util.h"

#include <chiaki/common.h>
#include <chiaki/discovery.h>

#include <getopt.h>
#include <stdio.h>
#include <string.h>

/* Also used by run --wake. */
int rp_wake_host(ChiakiLog *log, const Registration *reg, const char *host, double wait_s)
{
	uint64_t cred = 0;
	if(!registration_wake_credential(reg, &cred))
	{
		LOGE("wake", "The regist key in the registration file is not 1-8 hex characters; cannot compute the wake-up credential");
		return 1;
	}
	LOGI("wake", "Sending wake-up packet to %s (%s)", host, reg->ps5 ? "PS5" : "PS4");
	ChiakiErrorCode err = chiaki_discovery_wakeup(log, NULL, host, cred, reg->ps5);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGE("wake", "Sending the wake-up packet failed: %s", chiaki_error_string(err));
		return 1;
	}
	if(wait_s <= 0)
		return 0;
	LOGI("wake", "Waiting for the console to boot (up to %.0f s)...", wait_s);
	uint64_t deadline = mono_ns() + (uint64_t)(wait_s * 1e9);
	while(!g_stop_requested && mono_ns() < deadline)
	{
		DiscoveredHost d[2];
		int n = discovery_probe(log, host, 1.0, d, 2, true);
		if(n > 0 && d[0].state == CHIAKI_DISCOVERY_HOST_STATE_READY)
		{
			LOGI("wake", "Console is on (ready)");
			return 0;
		}
		if(n > 0)
			LOGD("wake", "Console state: %s", discovery_state_name(d[0].state));
	}
	LOGW("wake", "Timed out: the console has not reported ready");
	return 1;
}

static void usage(void)
{
	fprintf(stderr,
		"Usage: rpbridge wake [--reg PATH] [--host IP] [--wait S]\n"
		"  Send a wake-up packet with the regist key from the registration file (default " RP_DEFAULT_REG_PATH ").\n"
		"  --host IP   Override the console IP from the registration file\n"
		"  --wait S    Seconds to wait for the console to report ready after sending (default 0 = do not wait)\n"
		"  On the PS5, turn on Settings -> System -> Power Saving -> Features Available in Rest Mode -> Stay Connected to the Internet and Enable Turning On PS5 from Network.\n");
}

int cmd_wake(int argc, char **argv)
{
	const char *reg_path = RP_DEFAULT_REG_PATH, *host = NULL;
	double wait_s = 0;
	static const struct option opts[] = {
		{ "reg", required_argument, NULL, 'r' },
		{ "host", required_argument, NULL, 'h' },
		{ "wait", required_argument, NULL, 'w' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'H' },
		{ 0 }
	};
	optind = 1;
	optreset = 1;
	int ch;
	while((ch = getopt_long(argc, argv, "r:h:w:v", opts, NULL)) != -1)
	{
		switch(ch)
		{
			case 'r': reg_path = optarg; break;
			case 'h': host = optarg; break;
			case 'w':
				if(!parse_double(optarg, &wait_s) || wait_s < 0 || wait_s > 300)
				{
					fprintf(stderr, "--wait must be 0-300 seconds\n");
					return 2;
				}
				break;
			case 'v': rp_log_set_verbosity(rp_log_verbosity() + 1); break;
			case 'H': usage(); return 0;
			default: usage(); return 2;
		}
	}
	if(optind < argc)
	{
		usage();
		return 2;
	}
	install_signal_handlers();
	chiaki_lib_init();
	ChiakiLog log;
	rp_chiaki_log_init(&log);
	Registration reg;
	if(!registration_load(reg_path, &reg))
		return 1;
	return rp_wake_host(&log, &reg, host ? host : reg.host, wait_s);
}
