// PS5 registration data (JSON, mode 0600): host, host-id, nickname, target, regist key, RP key (morning)...
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/regist.h>

#include <stdbool.h>
#include <stdint.h>

#define RP_REG_FORMAT "rpbridge-ps5-registration"
#define RP_REG_FORMAT_VERSION 1

typedef struct {
	char host[256];            /* console IP (LAN) */
	char host_id[32];          /* discovery host-id (= MAC, 12 hex characters) */
	char nickname[64];         /* PS5 nickname, e.g. PS5-123 */
	bool ps5;
	int target;                /* ChiakiTarget, PS5 = 1000100 */
	char system_version[32];   /* system-version reported by discovery at registration time (may be empty) */
	uint8_t regist_key[CHIAKI_SESSION_AUTH_SIZE]; /* rp_regist_key (the hex returned by the PS5 decodes to ASCII characters; zero-padded to 16 bytes) */
	uint8_t rp_key[0x10];      /* RP key = ChiakiConnectInfo.morning */
	uint32_t rp_key_type;
	uint8_t server_mac[6];
	bool has_server_mac;
	char psn_account_id[32];   /* base64 (8-byte little-endian account ID) */
	char ap_ssid[0x30], ap_bssid[0x20], ap_key[0x50], ap_name[0x20];
	char login_pin[16];        /* console login passcode (optional; entered automatically when the session asks for it) */
	char registered_at[40];
	char source[64];
} Registration;

bool registration_load(const char *path, Registration *out);
bool registration_save(const char *path, const Registration *r);

/* ASCII form of the regist key (up to the first NUL) */
void registration_regist_key_ascii(const Registration *r, char *out, size_t out_size);
/* user-credential for wake-up: the regist key interpreted as a hex number (at most 8 characters), same as the chiaki-ng GUI */
bool registration_wake_credential(const Registration *r, uint64_t *cred);

const char *target_name(int target);
