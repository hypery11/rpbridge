// rpbridge register: register with the PS5 via the libchiaki regist API and save the data needed to connect as JSON (0600).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"

#include "log.h"
#include "registration.h"
#include "util.h"

#include <chiaki/base64.h>
#include <chiaki/common.h>
#include <chiaki/discovery.h>
#include <chiaki/regist.h>

#include <ctype.h>
#include <getopt.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void print_psn_help(FILE *f)
{
	fprintf(f,
		"\nHow to get your PSN account ID (--psn-account-id; base64 of the 8-byte account ID, for example \"AbCdEfGhIjk=\"):\n"
		"  Option A: the script scripts/psn-account-id.py that ships with chiaki-ng (the official Remote Play client's OAuth flow)\n"
		"    .venv/bin/pip install requests && .venv/bin/python third_party/chiaki-ng/scripts/psn-account-id.py\n"
		"    1) Open the URL the script prints in a browser and sign in to PSN\n"
		"    2) After sign-in the page only shows \"redirect\": paste the full URL from the address bar into the script (the code expires within minutes, so be quick)\n"
		"    3) The string below the script's last line \"This is your AccountID\" is the base64 value to use\n"
		"  Option B: the registration window of the chiaki-ng app: \"PSN Login\" (built-in browser sign-in) or \"Public Lookup\" (looks up your online ID\n"
		"    on the third-party service psn.flipscreen.games). If you already registered with chiaki-ng, import that registration:\n"
		"    python3 tools/import_chiaki_registration.py\n"
		"  Option C: if you know the decimal account ID (user_id), pass the number to --psn-account-id;\n"
		"    rpbridge converts it to base64 (8 bytes little-endian, same as the script).\n"
		"PIN (--pin): the 8-digit number on the PS5 under Settings -> System -> Remote Play -> Link Device (valid for a few minutes).\n"
		"While registering, the PS5 must be on (not in rest mode) and stay on the Link Device screen; the Mac and the PS5 must be on the same LAN.\n");
}

static void usage(void)
{
	fprintf(stderr,
		"Usage: rpbridge register --host IP --psn-account-id BASE64 --pin PIN [--out PATH] [--login-pin PIN]\n"
		"  --host IP              IP address of the PS5 (for example 192.0.2.10)\n"
		"  --psn-account-id ID    PSN account ID (base64, or a decimal number)\n"
		"  --pin PIN              8-digit PIN from the PS5 Link Device screen\n"
		"  --out PATH             Output file (default " RP_DEFAULT_REG_PATH ", mode 0600)\n"
		"  --login-pin PIN        (optional) Console login passcode; saved in the registration file and sent by run when asked\n");
	print_psn_help(stderr);
}

/* base64 (8 bytes) or decimal number -> 8 bytes */
static bool parse_account_id(const char *s, uint8_t out[CHIAKI_PSN_ACCOUNT_ID_SIZE], char *b64_out, size_t b64_size)
{
	bool all_digits = *s != '\0';
	for(const char *p = s; *p; p++)
		if(!isdigit((unsigned char)*p))
			all_digits = false;
	if(all_digits && strlen(s) >= 6 && strlen(s) <= 20)
	{
		unsigned long long v = strtoull(s, NULL, 10);
		for(int i = 0; i < CHIAKI_PSN_ACCOUNT_ID_SIZE; i++)
			out[i] = (uint8_t)(v >> (8 * i)); /* little-endian */
	}
	else
	{
		size_t n = CHIAKI_PSN_ACCOUNT_ID_SIZE + 4;
		uint8_t buf[CHIAKI_PSN_ACCOUNT_ID_SIZE + 4];
		if(chiaki_base64_decode(s, strlen(s), buf, &n) != CHIAKI_ERR_SUCCESS || n != CHIAKI_PSN_ACCOUNT_ID_SIZE)
			return false;
		memcpy(out, buf, CHIAKI_PSN_ACCOUNT_ID_SIZE);
	}
	return chiaki_base64_encode(out, CHIAKI_PSN_ACCOUNT_ID_SIZE, b64_out, b64_size) == CHIAKI_ERR_SUCCESS;
}

typedef struct {
	pthread_mutex_t mu;
	pthread_cond_t cond;
	bool done;
	ChiakiRegistEventType type;
	ChiakiRegisteredHost host;
} RegistCtx;

static void regist_cb(ChiakiRegistEvent *event, void *user)
{
	RegistCtx *ctx = user;
	pthread_mutex_lock(&ctx->mu);
	ctx->type = event->type;
	if(event->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && event->registered_host)
		ctx->host = *event->registered_host;
	ctx->done = true;
	pthread_cond_broadcast(&ctx->cond);
	pthread_mutex_unlock(&ctx->mu);
}

int cmd_register(int argc, char **argv)
{
	const char *host = NULL, *acct = NULL, *pin_s = NULL, *out_path = RP_DEFAULT_REG_PATH, *login_pin = NULL;
	static const struct option opts[] = {
		{ "host", required_argument, NULL, 'h' },
		{ "psn-account-id", required_argument, NULL, 'a' },
		{ "pin", required_argument, NULL, 'p' },
		{ "out", required_argument, NULL, 'o' },
		{ "login-pin", required_argument, NULL, 'l' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'H' },
		{ 0 }
	};
	optind = 1;
	optreset = 1;
	int ch;
	while((ch = getopt_long(argc, argv, "h:a:p:o:l:v", opts, NULL)) != -1)
	{
		switch(ch)
		{
			case 'h': host = optarg; break;
			case 'a': acct = optarg; break;
			case 'p': pin_s = optarg; break;
			case 'o': out_path = optarg; break;
			case 'l': login_pin = optarg; break;
			case 'v': rp_log_set_verbosity(rp_log_verbosity() + 1); break;
			case 'H': usage(); return 0;
			default: usage(); return 2;
		}
	}
	if(!host || !acct || !pin_s || optind < argc)
	{
		usage();
		return 2;
	}

	uint8_t account_id[CHIAKI_PSN_ACCOUNT_ID_SIZE];
	char account_b64[32];
	if(!parse_account_id(acct, account_id, account_b64, sizeof(account_b64)))
	{
		fprintf(stderr, "Invalid --psn-account-id: use the base64 of 8 bytes (12 characters, usually ending in =) or a decimal account ID.\n");
		print_psn_help(stderr);
		return 2;
	}
	if(strlen(pin_s) != 8 || strspn(pin_s, "0123456789") != 8)
	{
		fprintf(stderr, "--pin must be the 8 digits shown on the PS5 Link Device screen\n");
		return 2;
	}
	if(login_pin && (strlen(login_pin) < 4 || strlen(login_pin) > 8 || strspn(login_pin, "0123456789") != strlen(login_pin)))
	{
		fprintf(stderr, "--login-pin must be 4-8 digits\n");
		return 2;
	}
	uint32_t pin = (uint32_t)strtoul(pin_s, NULL, 10);

	install_signal_handlers();
	chiaki_lib_init();
	ChiakiLog log;
	rp_chiaki_log_init(&log);

	/* First confirm the console via discovery (sends SRCH only) */
	Registration reg;
	memset(&reg, 0, sizeof(reg));
	DiscoveredHost dh[4];
	int n = discovery_probe(&log, host, 2.0, dh, 4, true);
	if(n > 0)
	{
		LOGI("reg", "Console %s: %s %s \"%s\" host-id %s system-version %s", dh[0].addr, dh[0].ps5 ? "PS5" : "PS4",
				discovery_state_name(dh[0].state), dh[0].host_name, dh[0].host_id, dh[0].system_version);
		if(!dh[0].ps5)
		{
			LOGE("reg", "This console is not a PS5 (rpbridge can only register a PS5)");
			return 1;
		}
		if(dh[0].state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY)
		{
			LOGE("reg", "The PS5 is in rest mode. To register, turn it on and stay on the PIN screen under Settings -> System -> Remote Play -> Link Device.");
			return 1;
		}
		snprintf(reg.host_id, sizeof(reg.host_id), "%s", dh[0].host_id);
		snprintf(reg.nickname, sizeof(reg.nickname), "%s", dh[0].host_name);
		snprintf(reg.system_version, sizeof(reg.system_version), "%s", dh[0].system_version);
	}
	else
		LOGW("reg", "%s did not answer discovery; trying to register anyway (if it fails, check the IP, the subnet and macOS Local Network permission)", host);

	RegistCtx ctx;
	memset(&ctx, 0, sizeof(ctx));
	pthread_mutex_init(&ctx.mu, NULL);
	pthread_cond_init(&ctx.cond, NULL);

	ChiakiRegistInfo info;
	memset(&info, 0, sizeof(info));
	info.target = CHIAKI_TARGET_PS5_1;
	info.host = host;
	info.broadcast = false;
	info.psn_online_id = NULL;
	memcpy(info.psn_account_id, account_id, sizeof(info.psn_account_id));
	info.pin = pin;
	info.console_pin = login_pin ? (uint32_t)strtoul(login_pin, NULL, 10) : 0;
	info.holepunch_info = NULL;
	info.rudp = NULL;

	LOGI("reg", "Registering with %s (PS5, PIN %c%c******)...", host, pin_s[0], pin_s[1]);
	ChiakiRegist regist;
	if(chiaki_regist_start(&regist, &log, &info, regist_cb, &ctx) != CHIAKI_ERR_SUCCESS)
	{
		LOGE("reg", "chiaki_regist_start failed");
		return 1;
	}
	uint64_t deadline = mono_ns() + 30 * NS_PER_S;
	pthread_mutex_lock(&ctx.mu);
	while(!ctx.done && !g_stop_requested && mono_ns() < deadline)
	{
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 100 * 1000 * 1000;
		if(ts.tv_nsec >= 1000000000)
		{
			ts.tv_sec++;
			ts.tv_nsec -= 1000000000;
		}
		pthread_cond_timedwait(&ctx.cond, &ctx.mu, &ts);
	}
	bool done = ctx.done;
	pthread_mutex_unlock(&ctx.mu);
	if(!done)
	{
		LOGW("reg", "%s", g_stop_requested ? "Cancelled" : "Registration timed out (30 s)");
		chiaki_regist_stop(&regist);
	}
	chiaki_regist_fini(&regist);

	if(!done || ctx.type != CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS)
	{
		if(done && ctx.type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_FAILED)
			LOGE("reg", "Registration failed. Common causes: a wrong or expired PIN, a PSN account ID that does not belong to a user of this PS5, or the PS5 was not on the Link Device screen.");
		return 1;
	}

	ChiakiRegisteredHost *h = &ctx.host;
	snprintf(reg.host, sizeof(reg.host), "%s", host);
	reg.ps5 = chiaki_target_is_ps5(h->target);
	reg.target = (int)h->target;
	memcpy(reg.regist_key, h->rp_regist_key, sizeof(reg.regist_key));
	memcpy(reg.rp_key, h->rp_key, sizeof(reg.rp_key));
	reg.rp_key_type = h->rp_key_type;
	memcpy(reg.server_mac, h->server_mac, 6);
	reg.has_server_mac = true;
	if(!reg.host_id[0])
		hex_encode(h->server_mac, 6, reg.host_id, true);
	if(h->server_nickname[0])
		snprintf(reg.nickname, sizeof(reg.nickname), "%s", h->server_nickname);
	snprintf(reg.psn_account_id, sizeof(reg.psn_account_id), "%s", account_b64);
	snprintf(reg.ap_ssid, sizeof(reg.ap_ssid), "%s", h->ap_ssid);
	snprintf(reg.ap_bssid, sizeof(reg.ap_bssid), "%s", h->ap_bssid);
	snprintf(reg.ap_key, sizeof(reg.ap_key), "%s", h->ap_key);
	snprintf(reg.ap_name, sizeof(reg.ap_name), "%s", h->ap_name);
	if(login_pin)
		snprintf(reg.login_pin, sizeof(reg.login_pin), "%s", login_pin);
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(reg.registered_at, sizeof(reg.registered_at), "%Y-%m-%dT%H:%M:%S%z", &tm);
	snprintf(reg.source, sizeof(reg.source), "rpbridge register");

	if(!registration_save(out_path, &reg))
		return 1;
	char expanded[1024];
	expand_home(out_path, expanded, sizeof(expanded));
	LOGI("reg", "Registered %s (host-id %s, %s) -> saved to %s (0600)", reg.nickname, reg.host_id, target_name(reg.target), expanded);
	printf("Registered %s host-id %s -> %s\n", reg.nickname, reg.host_id, expanded);
	printf("Next: rpbridge run   (add --wake if the PS5 is in rest mode)\n");
	return 0;
}
