// PS5 註冊資料（JSON，權限 0600）：host、host-id、暱稱、target、regist key、RP key（morning）…
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <chiaki/regist.h>

#include <stdbool.h>
#include <stdint.h>

#define RP_REG_FORMAT "rpbridge-ps5-registration"
#define RP_REG_FORMAT_VERSION 1

typedef struct {
	char host[256];            /* 主機 IP（LAN） */
	char host_id[32];          /* discovery 的 host-id（= MAC，12 個十六進位字元） */
	char nickname[64];         /* PS5 暱稱，例如 PS5-123 */
	bool ps5;
	int target;                /* ChiakiTarget，PS5 = 1000100 */
	char system_version[32];   /* 註冊當時 discovery 回報的 system-version（可空） */
	uint8_t regist_key[CHIAKI_SESSION_AUTH_SIZE]; /* rp_regist_key（PS5 回傳的十六進位解碼後是 ASCII 字元，補 0 到 16 bytes） */
	uint8_t rp_key[0x10];      /* RP key = ChiakiConnectInfo.morning */
	uint32_t rp_key_type;
	uint8_t server_mac[6];
	bool has_server_mac;
	char psn_account_id[32];   /* base64（8 bytes little-endian 帳號 ID） */
	char ap_ssid[0x30], ap_bssid[0x20], ap_key[0x50], ap_name[0x20];
	char login_pin[16];        /* 主機登入密碼（選用；session 要求時自動輸入） */
	char registered_at[40];
	char source[64];
} Registration;

bool registration_load(const char *path, Registration *out);
bool registration_save(const char *path, const Registration *r);

/* regist key 的 ASCII 形式（到第一個 NUL 為止） */
void registration_regist_key_ascii(const Registration *r, char *out, size_t out_size);
/* 喚醒用的 user-credential：regist key 視為十六進位數字（最多 8 字元），與 chiaki-ng GUI 相同 */
bool registration_wake_credential(const Registration *r, uint64_t *cred);

const char *target_name(int target);
