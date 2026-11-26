// PS5 registration data load/save (json-c).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "registration.h"

#include "log.h"
#include "util.h"

#include <chiaki/common.h>
#include <chiaki/session.h>

#include <json-c/json.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char *target_name(int target)
{
	switch(target)
	{
		case CHIAKI_TARGET_PS4_8: return "PS4_8";
		case CHIAKI_TARGET_PS4_9: return "PS4_9";
		case CHIAKI_TARGET_PS4_10: return "PS4_10";
		case CHIAKI_TARGET_PS5_UNKNOWN: return "PS5_UNKNOWN";
		case CHIAKI_TARGET_PS5_1: return "PS5_1";
		default: return "UNKNOWN";
	}
}

void registration_regist_key_ascii(const Registration *r, char *out, size_t out_size)
{
	size_t n = 0;
	while(n < sizeof(r->regist_key) && r->regist_key[n] && n + 1 < out_size)
	{
		out[n] = isprint(r->regist_key[n]) ? (char)r->regist_key[n] : '?';
		n++;
	}
	out[n] = '\0';
}

bool registration_wake_credential(const Registration *r, uint64_t *cred)
{
	char ascii[CHIAKI_SESSION_AUTH_SIZE + 1];
	registration_regist_key_ascii(r, ascii, sizeof(ascii));
	size_t len = strlen(ascii);
	if(len == 0 || len > 8)
		return false;
	for(size_t i = 0; i < len; i++)
		if(!isxdigit((unsigned char)ascii[i]))
			return false;
	*cred = strtoull(ascii, NULL, 16);
	return true;
}

static const char *jstr(json_object *o, const char *key)
{
	json_object *v;
	if(!json_object_object_get_ex(o, key, &v) || !json_object_is_type(v, json_type_string))
		return NULL;
	return json_object_get_string(v);
}

static void copy_str(char *dst, size_t dst_size, const char *src)
{
	snprintf(dst, dst_size, "%s", src ? src : "");
}

bool registration_load(const char *path_in, Registration *out)
{
	memset(out, 0, sizeof(*out));
	char path[PATH_MAX];
	if(!expand_home(path_in, path, sizeof(path)))
	{
		LOGE("reg", "Path too long: %s", path_in);
		return false;
	}
	struct stat st;
	if(stat(path, &st) != 0)
	{
		LOGE("reg", "Registration file %s not found (run rpbridge register first, or import one with tools/import_chiaki_registration.py)", path);
		return false;
	}
	if(st.st_mode & 077)
		LOGW("reg", "%s has mode %03o but contains keys; chmod 600 is recommended", path, (unsigned)(st.st_mode & 0777));

	json_object *root = json_object_from_file(path);
	if(!root || !json_object_is_type(root, json_type_object))
	{
		LOGE("reg", "%s is not valid JSON: %s", path, json_util_get_last_err() ? json_util_get_last_err() : "?");
		if(root)
			json_object_put(root);
		return false;
	}

	bool ok = true;
	const char *fmt = jstr(root, "format");
	if(fmt && strcmp(fmt, RP_REG_FORMAT) != 0)
		LOGW("reg", "Registration file has format=%s, expected %s", fmt, RP_REG_FORMAT);

	copy_str(out->host, sizeof(out->host), jstr(root, "host"));
	copy_str(out->host_id, sizeof(out->host_id), jstr(root, "host_id"));
	copy_str(out->nickname, sizeof(out->nickname), jstr(root, "nickname"));
	copy_str(out->system_version, sizeof(out->system_version), jstr(root, "system_version"));
	copy_str(out->psn_account_id, sizeof(out->psn_account_id), jstr(root, "psn_account_id"));
	copy_str(out->ap_ssid, sizeof(out->ap_ssid), jstr(root, "ap_ssid"));
	copy_str(out->ap_bssid, sizeof(out->ap_bssid), jstr(root, "ap_bssid"));
	copy_str(out->ap_key, sizeof(out->ap_key), jstr(root, "ap_key"));
	copy_str(out->ap_name, sizeof(out->ap_name), jstr(root, "ap_name"));
	copy_str(out->login_pin, sizeof(out->login_pin), jstr(root, "login_pin"));
	copy_str(out->registered_at, sizeof(out->registered_at), jstr(root, "registered_at"));
	copy_str(out->source, sizeof(out->source), jstr(root, "source"));

	json_object *v;
	out->ps5 = true;
	if(json_object_object_get_ex(root, "ps5", &v))
		out->ps5 = json_object_get_boolean(v);
	out->target = out->ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
	if(json_object_object_get_ex(root, "target", &v) && json_object_is_type(v, json_type_int))
		out->target = json_object_get_int(v);
	if(json_object_object_get_ex(root, "rp_key_type", &v) && json_object_is_type(v, json_type_int))
		out->rp_key_type = (uint32_t)json_object_get_int64(v);

	const char *rk_hex = jstr(root, "regist_key_hex");
	const char *rk_ascii = jstr(root, "regist_key");
	if(rk_hex && hex_decode(rk_hex, out->regist_key, sizeof(out->regist_key)))
		;
	else if(rk_ascii && strlen(rk_ascii) > 0 && strlen(rk_ascii) <= sizeof(out->regist_key))
		memcpy(out->regist_key, rk_ascii, strlen(rk_ascii)); /* rest zero-padded */
	else
	{
		LOGE("reg", "Registration file is missing regist_key_hex (32 hex characters)");
		ok = false;
	}

	const char *rp_hex = jstr(root, "rp_key_hex");
	if(!rp_hex)
		rp_hex = jstr(root, "morning_hex");
	if(!rp_hex || !hex_decode(rp_hex, out->rp_key, sizeof(out->rp_key)))
	{
		LOGE("reg", "Registration file is missing rp_key_hex (RP key / morning, 32 hex characters)");
		ok = false;
	}

	const char *mac = jstr(root, "server_mac");
	if(mac)
	{
		char compact[13];
		size_t n = 0;
		for(const char *p = mac; *p && n < 12; p++)
			if(isxdigit((unsigned char)*p))
				compact[n++] = *p;
		compact[n] = '\0';
		out->has_server_mac = n == 12 && hex_decode(compact, out->server_mac, 6);
	}

	if(!out->host[0])
	{
		LOGE("reg", "Registration file is missing host (the PS5 IP address)");
		ok = false;
	}
	json_object_put(root);
	return ok;
}

bool registration_save(const char *path_in, const Registration *r)
{
	char path[PATH_MAX];
	if(!expand_home(path_in, path, sizeof(path)))
	{
		LOGE("reg", "Path too long: %s", path_in);
		return false;
	}
	if(!mkdir_parents(path, 0700))
	{
		LOGE("reg", "Cannot create the directory for %s: %s", path, strerror(errno));
		return false;
	}

	json_object *o = json_object_new_object();
	json_object_object_add(o, "format", json_object_new_string(RP_REG_FORMAT));
	json_object_object_add(o, "format_version", json_object_new_int(RP_REG_FORMAT_VERSION));
	json_object_object_add(o, "host", json_object_new_string(r->host));
	json_object_object_add(o, "host_id", json_object_new_string(r->host_id));
	json_object_object_add(o, "nickname", json_object_new_string(r->nickname));
	json_object_object_add(o, "ps5", json_object_new_boolean(r->ps5));
	json_object_object_add(o, "target", json_object_new_int(r->target));
	json_object_object_add(o, "target_name", json_object_new_string(target_name(r->target)));
	const char *rpv = chiaki_rp_version_string((ChiakiTarget)r->target);
	json_object_object_add(o, "rp_version", json_object_new_string(rpv ? rpv : ""));
	json_object_object_add(o, "system_version", json_object_new_string(r->system_version));

	char hex[2 * CHIAKI_SESSION_AUTH_SIZE + 1];
	hex_encode(r->regist_key, sizeof(r->regist_key), hex, false);
	json_object_object_add(o, "regist_key_hex", json_object_new_string(hex));
	char ascii[CHIAKI_SESSION_AUTH_SIZE + 1];
	registration_regist_key_ascii(r, ascii, sizeof(ascii));
	json_object_object_add(o, "regist_key", json_object_new_string(ascii));
	hex_encode(r->rp_key, sizeof(r->rp_key), hex, false);
	json_object_object_add(o, "rp_key_hex", json_object_new_string(hex));
	json_object_object_add(o, "rp_key_type", json_object_new_int64(r->rp_key_type));
	if(r->has_server_mac)
	{
		char mac[18];
		snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", r->server_mac[0], r->server_mac[1],
				r->server_mac[2], r->server_mac[3], r->server_mac[4], r->server_mac[5]);
		json_object_object_add(o, "server_mac", json_object_new_string(mac));
	}
	json_object_object_add(o, "psn_account_id", json_object_new_string(r->psn_account_id));
	json_object_object_add(o, "ap_ssid", json_object_new_string(r->ap_ssid));
	json_object_object_add(o, "ap_bssid", json_object_new_string(r->ap_bssid));
	json_object_object_add(o, "ap_key", json_object_new_string(r->ap_key));
	json_object_object_add(o, "ap_name", json_object_new_string(r->ap_name));
	json_object_object_add(o, "login_pin", json_object_new_string(r->login_pin));
	json_object_object_add(o, "registered_at", json_object_new_string(r->registered_at));
	json_object_object_add(o, "source", json_object_new_string(r->source));

	const char *text = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_NOSLASHESCAPE);

	char tmp[PATH_MAX];
	snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
	bool ok = fd >= 0;
	if(!ok)
		LOGE("reg", "Cannot create %s: %s", tmp, strerror(errno));
	if(ok)
	{
		size_t len = strlen(text), off = 0;
		while(ok && off < len)
		{
			ssize_t w = write(fd, text + off, len - off);
			if(w <= 0)
				ok = false;
			else
				off += (size_t)w;
		}
		if(ok && write(fd, "\n", 1) != 1)
			ok = false;
		if(ok && fsync(fd) != 0)
			ok = false;
		fchmod(fd, 0600);
		close(fd);
		if(ok && rename(tmp, path) != 0)
			ok = false;
		if(!ok)
		{
			LOGE("reg", "Cannot write %s: %s", path, strerror(errno));
			unlink(tmp);
		}
	}
	json_object_put(o);
	if(ok)
		chmod(path, 0600);
	return ok;
}
