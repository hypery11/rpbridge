// rpbridge discover: find PS5/PS4 consoles on the LAN (sends discovery SRCH packets only).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"

#include "log.h"
#include "util.h"

#include <chiaki/common.h>
#include <chiaki/discovery.h>

#include <json-c/json.h>

#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *discovery_state_name(int state)
{
	return chiaki_discovery_host_state_string((ChiakiDiscoveryHostState)state);
}

typedef struct {
	pthread_mutex_t mu;
	DiscoveredHost *hosts;
	int max;
	int count;
} ProbeCtx;

static void copy_s(char *dst, size_t n, const char *src)
{
	snprintf(dst, n, "%s", src ? src : "");
}

static void probe_cb(ChiakiDiscoveryHost *h, void *user)
{
	ProbeCtx *ctx = user;
	DiscoveredHost d;
	memset(&d, 0, sizeof(d));
	copy_s(d.addr, sizeof(d.addr), h->host_addr);
	d.state = (int)h->state;
	copy_s(d.host_type, sizeof(d.host_type), h->host_type);
	copy_s(d.host_name, sizeof(d.host_name), h->host_name);
	copy_s(d.host_id, sizeof(d.host_id), h->host_id);
	copy_s(d.system_version, sizeof(d.system_version), h->system_version);
	copy_s(d.protocol_version, sizeof(d.protocol_version), h->device_discovery_protocol_version);
	d.request_port = h->host_request_port;
	copy_s(d.running_app_titleid, sizeof(d.running_app_titleid), h->running_app_titleid);
	copy_s(d.running_app_name, sizeof(d.running_app_name), h->running_app_name);
	d.ps5 = chiaki_discovery_host_is_ps5(h) || strcmp(d.host_type, "PS5") == 0;

	pthread_mutex_lock(&ctx->mu);
	int idx = -1;
	for(int i = 0; i < ctx->count; i++)
	{
		if(strcmp(ctx->hosts[i].addr, d.addr) == 0 && strcmp(ctx->hosts[i].host_id, d.host_id) == 0)
		{
			idx = i;
			break;
		}
	}
	if(idx < 0)
	{
		if(ctx->count < ctx->max)
			ctx->hosts[ctx->count++] = d;
	}
	else if(!(ctx->hosts[idx].ps5 && !d.ps5))
	{
		/* The same console may reply once on the PS4 port and once on the PS5 port; keep the PS5-protocol entry, otherwise the latest reply wins */
		ctx->hosts[idx] = d;
	}
	pthread_mutex_unlock(&ctx->mu);
	LOGD("disc", "Reply: %s %s %s %s", d.addr, d.host_type, discovery_state_name(d.state), d.host_name);
}

typedef struct {
	struct sockaddr_in addr;
} Target;

static int collect_targets(const char *host, Target *t, int max)
{
	int n = 0;
	if(host)
	{
		struct addrinfo hints, *ai = NULL;
		memset(&hints, 0, sizeof(hints));
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_DGRAM;
		if(getaddrinfo(host, NULL, &hints, &ai) != 0 || !ai)
		{
			LOGE("disc", "Cannot resolve host %s", host);
			return -1;
		}
		memcpy(&t[n++].addr, ai->ai_addr, sizeof(struct sockaddr_in));
		freeaddrinfo(ai);
		return n;
	}
	/* Broadcast: the subnet broadcast address of every active network interface (e.g. 192.0.2.255).
	 * 255.255.255.255 is not used directly: if the default route is a VPN (utun, no broadcast) it fails with EADDRNOTAVAIL.
	 * Fall back to 255.255.255.255 only when no interface is found. */
	struct ifaddrs *ifap = NULL;
	if(getifaddrs(&ifap) == 0)
	{
		for(struct ifaddrs *a = ifap; a && n < max; a = a->ifa_next)
		{
			if(!a->ifa_addr || a->ifa_addr->sa_family != AF_INET)
				continue;
			if(!(a->ifa_flags & IFF_UP) || !(a->ifa_flags & IFF_BROADCAST) || (a->ifa_flags & IFF_LOOPBACK))
				continue;
			if(!a->ifa_broadaddr || a->ifa_broadaddr->sa_family != AF_INET)
				continue;
			struct sockaddr_in *b = (struct sockaddr_in *)a->ifa_broadaddr;
			bool dup = false;
			for(int i = 0; i < n; i++)
				if(t[i].addr.sin_addr.s_addr == b->sin_addr.s_addr)
					dup = true;
			if(dup)
				continue;
			memset(&t[n].addr, 0, sizeof(t[n].addr));
			t[n].addr.sin_family = AF_INET;
			t[n].addr.sin_len = sizeof(struct sockaddr_in);
			t[n].addr.sin_addr = b->sin_addr;
			char buf[INET_ADDRSTRLEN];
			LOGD("disc", "Broadcast target %s (%s)", inet_ntop(AF_INET, &b->sin_addr, buf, sizeof(buf)), a->ifa_name);
			n++;
		}
		freeifaddrs(ifap);
	}
	if(n == 0)
	{
		memset(&t[n].addr, 0, sizeof(t[n].addr));
		t[n].addr.sin_family = AF_INET;
		t[n].addr.sin_len = sizeof(struct sockaddr_in);
		t[n].addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
		n++;
	}
	return n;
}

int discovery_probe(ChiakiLog *log, const char *host, double timeout_s, DiscoveredHost *out, int max, bool stop_on_first)
{
	Target targets[16];
	int nt = collect_targets(host, targets, 16);
	if(nt <= 0)
		return -1;

	ChiakiDiscovery disc;
	if(chiaki_discovery_init(&disc, log, AF_INET) != CHIAKI_ERR_SUCCESS)
	{
		LOGE("disc", "Cannot create the discovery socket");
		return -1;
	}
	ProbeCtx ctx;
	memset(&ctx, 0, sizeof(ctx));
	pthread_mutex_init(&ctx.mu, NULL);
	ctx.hosts = out;
	ctx.max = max;

	ChiakiDiscoveryThread thread;
	if(chiaki_discovery_thread_start(&thread, &disc, probe_cb, &ctx) != CHIAKI_ERR_SUCCESS)
	{
		LOGE("disc", "Cannot start the discovery thread");
		chiaki_discovery_fini(&disc);
		pthread_mutex_destroy(&ctx.mu);
		return -1;
	}

	uint64_t t0 = mono_ns();
	uint64_t deadline = t0 + (uint64_t)(timeout_s * 1e9);
	uint64_t next_send = t0;
	int sends_ok = 0, sends_fail = 0;
	while(!g_stop_requested)
	{
		uint64_t now = mono_ns();
		if(now >= deadline)
			break;
		if(now >= next_send)
		{
			for(int i = 0; i < nt; i++)
			{
				for(int proto = 0; proto < 2; proto++)
				{
					ChiakiDiscoveryPacket pkt;
					memset(&pkt, 0, sizeof(pkt));
					pkt.cmd = CHIAKI_DISCOVERY_CMD_SRCH;
					pkt.protocol_version = proto ? CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4 : CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5;
					struct sockaddr_in a = targets[i].addr;
					a.sin_port = htons(proto ? CHIAKI_DISCOVERY_PORT_PS4 : CHIAKI_DISCOVERY_PORT_PS5);
					if(chiaki_discovery_send(&disc, &pkt, (struct sockaddr *)&a, sizeof(a)) == CHIAKI_ERR_SUCCESS)
						sends_ok++;
					else
						sends_fail++;
				}
			}
			next_send = now + 500 * NS_PER_MS; /* UDP can drop packets; resend every 0.5 s */
		}
		if(stop_on_first)
		{
			pthread_mutex_lock(&ctx.mu);
			int c = ctx.count;
			pthread_mutex_unlock(&ctx.mu);
			if(c > 0)
				break;
		}
		sleep_ms(20);
	}
	chiaki_discovery_thread_stop(&thread);
	chiaki_discovery_fini(&disc);

	if(sends_ok == 0 && sends_fail > 0)
		LOGE("disc", "No discovery packet could be sent. If the error is \"No route to host\", macOS has usually denied Local Network access: in System Settings -> Privacy & Security -> Local Network, allow the terminal app that runs rpbridge.");
	int count = ctx.count;
	pthread_mutex_destroy(&ctx.mu);
	return count;
}

static void usage(void)
{
	fprintf(stderr,
		"Usage: rpbridge discover [--host IP] [--timeout S] [--json] [-v]\n"
		"  Find PS5/PS4 consoles on the LAN and list their state (ready/standby), name, host-id and firmware (system-version).\n"
		"  --host IP     Ask only this console (unicast); broadcast if omitted\n"
		"  --timeout S   Seconds to wait (default 2)\n"
		"  --json        Print JSON to stdout (for tools)\n");
}

int cmd_discover(int argc, char **argv)
{
	const char *host = NULL;
	double timeout_s = 2.0;
	bool json = false;
	static const struct option opts[] = {
		{ "host", required_argument, NULL, 'h' },
		{ "timeout", required_argument, NULL, 't' },
		{ "json", no_argument, NULL, 'j' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'H' },
		{ 0 }
	};
	optind = 1;
	optreset = 1;
	int ch;
	while((ch = getopt_long(argc, argv, "h:t:jv", opts, NULL)) != -1)
	{
		switch(ch)
		{
			case 'h': host = optarg; break;
			case 't':
				if(!parse_double(optarg, &timeout_s) || timeout_s <= 0 || timeout_s > 120)
				{
					fprintf(stderr, "--timeout must be 0-120 seconds\n");
					return 2;
				}
				break;
			case 'j': json = true; break;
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

	DiscoveredHost hosts[32];
	if(!json)
		LOGI("disc", "Searching (%s, %.1f s)...", host ? host : "broadcast", timeout_s);
	int n = discovery_probe(&log, host, timeout_s, hosts, 32, false);
	if(n < 0)
		return 1;

	if(json)
	{
		json_object *arr = json_object_new_array();
		for(int i = 0; i < n; i++)
		{
			DiscoveredHost *d = &hosts[i];
			json_object *o = json_object_new_object();
			json_object_object_add(o, "host", json_object_new_string(d->addr));
			json_object_object_add(o, "state", json_object_new_string(discovery_state_name(d->state)));
			json_object_object_add(o, "type", json_object_new_string(d->ps5 ? "PS5" : (d->host_type[0] ? d->host_type : "PS4")));
			json_object_object_add(o, "name", json_object_new_string(d->host_name));
			json_object_object_add(o, "host_id", json_object_new_string(d->host_id));
			json_object_object_add(o, "system_version", json_object_new_string(d->system_version));
			json_object_object_add(o, "protocol_version", json_object_new_string(d->protocol_version));
			json_object_object_add(o, "request_port", json_object_new_int(d->request_port));
			json_object_object_add(o, "running_app_titleid", json_object_new_string(d->running_app_titleid));
			json_object_object_add(o, "running_app_name", json_object_new_string(d->running_app_name));
			json_object_array_add(arr, o);
		}
		printf("%s\n", json_object_to_json_string_ext(arr, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE));
		json_object_put(arr);
		return n > 0 ? 0 : 1;
	}

	if(n == 0)
	{
		printf("No consoles found.\n");
		printf("  - The PS5 must be on or in rest mode (Settings -> System -> Power Saving -> Features Available in Rest Mode: Stay Connected to the Internet, Enable Turning On PS5 from Network)\n");
		printf("  - The Mac and the PS5 must be on the same subnet; use --host <PS5 IP> for unicast\n");
		printf("  - The first time, macOS asks for Local Network permission: click Allow (System Settings -> Privacy & Security -> Local Network)\n");
		return 1;
	}
	printf("Found %d console(s):\n", n);
	printf("  %-15s %-4s %-8s %-20s %-14s %s\n", "ADDRESS", "TYPE", "STATE", "NAME", "HOST-ID", "FIRMWARE(system-version)");
	for(int i = 0; i < n; i++)
	{
		DiscoveredHost *d = &hosts[i];
		printf("  %-15s %-4s %-8s %-20s %-14s %s", d->addr, d->ps5 ? "PS5" : (d->host_type[0] ? d->host_type : "PS4"),
				discovery_state_name(d->state), d->host_name[0] ? d->host_name : "-", d->host_id[0] ? d->host_id : "-",
				d->system_version[0] ? d->system_version : "-");
		if(d->running_app_name[0])
			printf("  running: %s (%s)", d->running_app_name, d->running_app_titleid);
		printf("\n");
	}
	return 0;
}
