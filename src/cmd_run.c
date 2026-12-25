// rpbridge run: open a PS5 Remote Play session (LAN); video -> shared memory; UDP commands / physical controller -> arbitration -> PS5.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"

#include "control.h"
#include "gamepad.h"
#include "log.h"
#include "registration.h"
#include "shm_ring.h"
#include "util.h"
#include "video.h"

#include <chiaki/base64.h>
#include <chiaki/common.h>
#include <chiaki/controller.h>
#include <chiaki/discovery.h>
#include <chiaki/session.h>

#include <getopt.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RP_EXIT_LOGIN_PIN 4 /* console asks for the login passcode but none is configured */

typedef struct {
	ChiakiSession session;
	atomic_bool connected;
	atomic_bool quit;
	atomic_int quit_reason;
	atomic_bool pin_requested;
	atomic_bool pin_incorrect;
	pthread_mutex_t mu;
	char quit_reason_str[256];
	char nickname[64];
} RunCtx;

static const char *quit_hint(ChiakiQuitReason r)
{
	switch(r)
	{
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE:
			return "The PS5 allows only one Remote Play client at a time: close the official PS Remote Play app, chiaki-ng, PlayStation Portal or any other rpbridge, then try again.";
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED:
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN:
		case CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED:
		case CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED:
			return "Cannot reach the console: the PS5 may be in rest mode (add --wake), its IP may have changed (rpbridge discover), Remote Play may be off on the PS5, or macOS denied Local Network access.";
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH:
			return "Remote Play version mismatch: the console firmware may have been updated; update chiaki-ng (third_party) and rebuild.";
		case CHIAKI_QUIT_REASON_CTRL_UNKNOWN:
			return "Ctrl failed: usually the registration key is no longer valid (open Link Device on the PS5 again and re-run register).";
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN:
			return "The console shut down or entered rest mode.";
		default:
			return NULL;
	}
}

static void event_cb(ChiakiEvent *e, void *user)
{
	RunCtx *ctx = user;
	switch(e->type)
	{
		case CHIAKI_EVENT_CONNECTED:
			atomic_store(&ctx->connected, true);
			LOGI("session", "Connected: Remote Play stream started (controller state starts neutral)");
			break;
		case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
			/* This callback runs while libchiaki holds the session state_mutex; calling set_login_pin directly here would deadlock, so hand it to the main thread */
			atomic_store(&ctx->pin_incorrect, e->login_pin_request.pin_incorrect);
			atomic_store(&ctx->pin_requested, true);
			break;
		case CHIAKI_EVENT_NICKNAME_RECEIVED:
			pthread_mutex_lock(&ctx->mu);
			snprintf(ctx->nickname, sizeof(ctx->nickname), "%.*s", (int)sizeof(e->server_nickname), e->server_nickname);
			pthread_mutex_unlock(&ctx->mu);
			LOGI("session", "Console nickname: %.*s", (int)sizeof(e->server_nickname), e->server_nickname);
			break;
		case CHIAKI_EVENT_QUIT:
		{
			atomic_store(&ctx->connected, false);
			pthread_mutex_lock(&ctx->mu);
			snprintf(ctx->quit_reason_str, sizeof(ctx->quit_reason_str), "%s", e->quit.reason_str ? e->quit.reason_str : "");
			pthread_mutex_unlock(&ctx->mu);
			atomic_store(&ctx->quit_reason, (int)e->quit.reason);
			const char *hint = quit_hint(e->quit.reason);
			const char *rs = e->quit.reason_str;
			rp_log(chiaki_quit_reason_is_error(e->quit.reason) ? RP_LOG_ERROR : RP_LOG_INFO, "session",
					"Session ended: %s%s%s%s", chiaki_quit_reason_string(e->quit.reason),
					rs ? " (" : "", rs ? rs : "", rs ? ")" : "");
			if(hint)
				LOGW("session", "Hint: %s", hint);
			atomic_store(&ctx->quit, true);
			break;
		}
		case CHIAKI_EVENT_KEYBOARD_OPEN:
			LOGW("session", "The console opened the on-screen keyboard (rpbridge does not type text; close it with a physical gamepad)");
			break;
		case CHIAKI_EVENT_VIDEO_FEC_FAILURE:
			LOGD("session", "Video FEC failure (frame %d, IDR requested: %s)", e->video_fec_failure.frame_index,
					e->video_fec_failure.idr_request_sent ? "yes" : "no");
			break;
		case CHIAKI_EVENT_RUMBLE:
		{
			/* Rumble: GTA6 may rumble on impact -> collision-detection signal (logged for now, to be fed into telemetry later) */
			static uint8_t last_l = 0, last_r = 0;
			uint8_t l = e->rumble.left, r = e->rumble.right;
			if(l != last_l || r != last_r)
				LOGI("rumble", "left=%u right=%u", l, r);
			last_l = l;
			last_r = r;
			break;
		}
		case CHIAKI_EVENT_TRIGGER_EFFECTS:
		case CHIAKI_EVENT_LED_COLOR:
		case CHIAKI_EVENT_PLAYER_INDEX:
		case CHIAKI_EVENT_HAPTIC_INTENSITY:
		case CHIAKI_EVENT_TRIGGER_INTENSITY:
		case CHIAKI_EVENT_MOTION_RESET:
		case CHIAKI_EVENT_KEYBOARD_TEXT_CHANGE:
		case CHIAKI_EVENT_KEYBOARD_REMOTE_CLOSE:
		case CHIAKI_EVENT_HOLEPUNCH:
		case CHIAKI_EVENT_REGIST:
		default:
			LOGT("session", "Event %d (ignored)", (int)e->type);
			break;
	}
}

static void apply_to_ps5(const rpb_pad_t *pad, ArbSource source, void *user)
{
	RunCtx *ctx = user;
	ChiakiControllerState st;
	chiaki_controller_state_set_idle(&st); /* touch, gyro, accelerometer stay at idle values */
	st.buttons = pad->buttons & 0xFFFFu;   /* ChiakiControllerButton only (bits 0..15) */
	st.l2_state = pad->l2;
	st.r2_state = pad->r2;
	st.left_x = pad->lx;
	st.left_y = pad->ly;
	st.right_x = pad->rx;
	st.right_y = pad->ry;
	chiaki_session_set_controller_state(&ctx->session, &st);
	(void)source;
}

static void usage(void)
{
	fprintf(stderr,
		"Usage: rpbridge run [options]\n"
		"  --reg PATH            Registration file (default " RP_DEFAULT_REG_PATH ")\n"
		"  --host IP             Override the console IP from the registration file\n"
		"  --wake                Send a wake-up packet and wait for the console to boot before connecting (up to 30 s)\n"
		"  --resolution R        360p|540p|720p|1080p (default 1080p)\n"
		"  --fps N               30|60 (default 60)\n"
		"  --bitrate KBPS        Default depends on resolution (1080p 15000, 720p 10000)\n"
		"  --codec C             h264|h265 (default h264; H.264 is recommended on macOS)\n"
		"  --no-video            Keep the session but do not decode or write shared memory (camera mode)\n"
		"  --shm NAME            Shared memory name (default /rpb_frames)\n"
		"  --cmd-port N          Command UDP port (default 47001)\n"
		"  --telem-port N        Telemetry UDP port (default 47002)\n"
		"  --allow-buttons MASK  Button bits the autopilot may press (ChiakiControllerButton; default 0 = block all)\n"
		"  --intercept-buttons MASK  Physical gamepad buttons not passed to the console (gestures for your controller program; default 0x2000 = Create)\n"
		"  --human-deadzone N    Radial deadzone for physical gamepad sticks (0-16000, default 2600, about 8%%; prevents drift when the in-game deadzone is 0)\n"
		"  --no-merge-gas        Turn off throttle merge (default: pressing only R2 while the autopilot drives accelerates; the autopilot keeps steering)\n"
		"  --no-gamepad          Do not use physical gamepads on the Mac\n"
		"  --watchdog-ms N       Command timeout (default 100)\n"
		"  --keepalive-s N       After N s with no input at all, nudge the left stick so the PS5 does not sleep (default 180; 0 = off)\n"
		"  --login-pin PIN       Console login passcode (if the PS5 user has one)\n"
		"  -v                    Verbose logs (-vv for more)\n");
}

int cmd_run(int argc, char **argv)
{
	const char *reg_path = RP_DEFAULT_REG_PATH, *host_override = NULL, *shm_name = RPB_SHM_DEFAULT_NAME;
	const char *login_pin_arg = NULL;
	bool wake = false, no_video = false, no_gamepad = false;
	ChiakiVideoResolutionPreset res = CHIAKI_VIDEO_RESOLUTION_PRESET_1080p;
	ChiakiVideoFPSPreset fps = CHIAKI_VIDEO_FPS_PRESET_60;
	long bitrate = 0, cmd_port = RPB_CMD_PORT, telem_port = RPB_TELEM_PORT, watchdog_ms = RPB_WATCHDOG_MS;
	long keepalive_s = 180;
	ChiakiCodec codec = CHIAKI_CODEC_H264;
	uint32_t allow_buttons = 0;
	uint32_t intercept_buttons = 0x2000; /* CHIAKI_CONTROLLER_BUTTON_SHARE (the DualSense Create button) */
	long human_deadzone = 2600;
	bool merge_gas = true;

	enum { O_RES = 1000, O_FPS, O_BITRATE, O_CODEC, O_NOVIDEO, O_SHM, O_CMD, O_TELEM, O_ALLOW, O_NOPAD, O_WD, O_WAKE, O_PIN, O_KEEPALIVE, O_INTERCEPT, O_DEADZONE, O_NOMERGE };
	static const struct option opts[] = {
		{ "reg", required_argument, NULL, 'r' },
		{ "host", required_argument, NULL, 'h' },
		{ "wake", no_argument, NULL, O_WAKE },
		{ "resolution", required_argument, NULL, O_RES },
		{ "fps", required_argument, NULL, O_FPS },
		{ "bitrate", required_argument, NULL, O_BITRATE },
		{ "codec", required_argument, NULL, O_CODEC },
		{ "no-video", no_argument, NULL, O_NOVIDEO },
		{ "shm", required_argument, NULL, O_SHM },
		{ "cmd-port", required_argument, NULL, O_CMD },
		{ "telem-port", required_argument, NULL, O_TELEM },
		{ "allow-buttons", required_argument, NULL, O_ALLOW },
		{ "intercept-buttons", required_argument, NULL, O_INTERCEPT },
		{ "human-deadzone", required_argument, NULL, O_DEADZONE },
		{ "no-merge-gas", no_argument, NULL, O_NOMERGE },
		{ "no-gamepad", no_argument, NULL, O_NOPAD },
		{ "watchdog-ms", required_argument, NULL, O_WD },
		{ "keepalive-s", required_argument, NULL, O_KEEPALIVE },
		{ "login-pin", required_argument, NULL, O_PIN },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'H' },
		{ 0 }
	};
	optind = 1;
	optreset = 1;
	int ch;
	while((ch = getopt_long(argc, argv, "r:h:v", opts, NULL)) != -1)
	{
		switch(ch)
		{
			case 'r': reg_path = optarg; break;
			case 'h': host_override = optarg; break;
			case O_WAKE: wake = true; break;
			case O_RES:
				if(!strcmp(optarg, "360p")) res = CHIAKI_VIDEO_RESOLUTION_PRESET_360p;
				else if(!strcmp(optarg, "540p")) res = CHIAKI_VIDEO_RESOLUTION_PRESET_540p;
				else if(!strcmp(optarg, "720p")) res = CHIAKI_VIDEO_RESOLUTION_PRESET_720p;
				else if(!strcmp(optarg, "1080p")) res = CHIAKI_VIDEO_RESOLUTION_PRESET_1080p;
				else { fprintf(stderr, "--resolution must be 360p|540p|720p|1080p\n"); return 2; }
				break;
			case O_FPS:
				if(!strcmp(optarg, "30")) fps = CHIAKI_VIDEO_FPS_PRESET_30;
				else if(!strcmp(optarg, "60")) fps = CHIAKI_VIDEO_FPS_PRESET_60;
				else { fprintf(stderr, "--fps must be 30 or 60\n"); return 2; }
				break;
			case O_BITRATE:
				if(!parse_int_range(optarg, 1000, 100000, &bitrate)) { fprintf(stderr, "--bitrate must be 1000-100000 kbps\n"); return 2; }
				break;
			case O_CODEC:
				if(!strcmp(optarg, "h264")) codec = CHIAKI_CODEC_H264;
				else if(!strcmp(optarg, "h265") || !strcmp(optarg, "hevc")) codec = CHIAKI_CODEC_H265;
				else { fprintf(stderr, "--codec must be h264 or h265\n"); return 2; }
				break;
			case O_NOVIDEO: no_video = true; break;
			case O_SHM: shm_name = optarg; break;
			case O_CMD:
				if(!parse_int_range(optarg, 1, 65535, &cmd_port)) { fprintf(stderr, "Invalid --cmd-port\n"); return 2; }
				break;
			case O_TELEM:
				if(!parse_int_range(optarg, 1, 65535, &telem_port)) { fprintf(stderr, "Invalid --telem-port\n"); return 2; }
				break;
			case O_ALLOW:
				if(!parse_u32(optarg, &allow_buttons)) { fprintf(stderr, "--allow-buttons must be an integer (0x prefix allowed)\n"); return 2; }
				break;
			case O_INTERCEPT:
				if(!parse_u32(optarg, &intercept_buttons)) { fprintf(stderr, "--intercept-buttons must be an integer (0x prefix allowed)\n"); return 2; }
				break;
			case O_DEADZONE:
				if(!parse_int_range(optarg, 0, 16000, &human_deadzone)) { fprintf(stderr, "--human-deadzone must be 0-16000\n"); return 2; }
				break;
			case O_NOMERGE: merge_gas = false; break;
			case O_NOPAD: no_gamepad = true; break;
			case O_WD:
				if(!parse_int_range(optarg, 10, 5000, &watchdog_ms)) { fprintf(stderr, "--watchdog-ms must be 10-5000\n"); return 2; }
				break;
			case O_KEEPALIVE:
				if(!parse_int_range(optarg, 0, 3600, &keepalive_s)) { fprintf(stderr, "--keepalive-s must be 0-3600\n"); return 2; }
				break;
			case O_PIN: login_pin_arg = optarg; break;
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

	Registration reg;
	if(!registration_load(reg_path, &reg))
		return 1;
	const char *host = host_override ? host_override : reg.host;
	const char *login_pin = login_pin_arg ? login_pin_arg : (reg.login_pin[0] ? reg.login_pin : NULL);

	install_signal_handlers();
	if(chiaki_lib_init() != CHIAKI_ERR_SUCCESS)
	{
		LOGE("run", "chiaki_lib_init failed");
		return 1;
	}
	static ChiakiLog log;
	rp_chiaki_log_init(&log);

	LOGI("run", "rpbridge " RPBRIDGE_VERSION " (libchiaki " RPBRIDGE_CHIAKI_VERSION ") -> %s \"%s\" host-id %s", host, reg.nickname, reg.host_id);
	if(allow_buttons)
		LOGW("run", "Autopilot button allowlist = 0x%04x (the safe default is 0; are you sure the autopilot should press buttons?)", allow_buttons);

	if(wake)
	{
		if(rp_wake_host(&log, &reg, host, 30.0) != 0)
			LOGW("run", "Console did not report ready after wake-up; connecting anyway");
	}
	else
	{
		DiscoveredHost d[2];
		int n = discovery_probe(&log, host, 1.5, d, 2, true);
		if(n > 0)
		{
			LOGI("run", "Console state: %s (system-version %s)", discovery_state_name(d[0].state), d[0].system_version);
			if(d[0].state == CHIAKI_DISCOVERY_HOST_STATE_STANDBY)
			{
				LOGE("run", "Console is in rest mode and cannot start Remote Play; add --wake to wake it first (or turn it on with a gamepad)");
				return 1;
			}
		}
		else
			LOGW("run", "%s did not answer discovery (connecting anyway)", host);
	}
	if(g_stop_requested)
		return 0;

	RunCtx *ctx = calloc(1, sizeof(RunCtx));
	if(!ctx)
		return 1;
	pthread_mutex_init(&ctx->mu, NULL);
	atomic_init(&ctx->connected, false);
	atomic_init(&ctx->quit, false);
	atomic_init(&ctx->quit_reason, CHIAKI_QUIT_REASON_NONE);
	atomic_init(&ctx->pin_requested, false);
	atomic_init(&ctx->pin_incorrect, false);

	int rc = 0; /* 0 normal exit, 1 config/startup error, 2 connection lost, 4 login passcode required (RP_EXIT_LOGIN_PIN) */
	static VideoStats vstats;
	video_stats_init(&vstats);
	static ShmRing ring;
	static Video video;
	bool ring_ok = false, video_ok = false, session_ok = false, control_ok = false, gamepad_ok = false;
	Control *control = calloc(1, sizeof(Control));
	if(!control)
	{
		free(ctx);
		return 1;
	}

	unsigned max_fps = fps == CHIAKI_VIDEO_FPS_PRESET_30 ? 30 : 60;
	if(!no_video)
	{
		if(!shm_ring_create(&ring, shm_name, RPB_SHM_DEFAULT_MAX_W, RPB_SHM_DEFAULT_MAX_H, RPB_SHM_DEFAULT_SLOTS, "remoteplay"))
		{
			rc = 1;
			goto cleanup;
		}
		ring_ok = true;
		if(!video_init(&video, &log, codec, max_fps, &ring, &vstats))
		{
			rc = 1;
			goto cleanup;
		}
		video_ok = true;
	}

	ChiakiConnectInfo ci;
	memset(&ci, 0, sizeof(ci));
	ci.ps5 = reg.ps5;
	ci.host = host;
	memcpy(ci.regist_key, reg.regist_key, sizeof(ci.regist_key));
	memcpy(ci.morning, reg.rp_key, sizeof(ci.morning));
	chiaki_connect_video_profile_preset(&ci.video_profile, res, fps);
	if(bitrate > 0)
		ci.video_profile.bitrate = (unsigned)bitrate;
	ci.video_profile.codec = codec;
	ci.video_profile_auto_downgrade = true;
	ci.enable_keyboard = false;
	ci.enable_dualsense = true;
	/* Audio is always dropped at the takion layer (not decoded, not played); with --no-video, video is dropped too */
	ci.audio_video_disabled = no_video ? CHIAKI_AUDIO_VIDEO_DISABLED : CHIAKI_AUDIO_DISABLED;
	ci.auto_regist = false;
	ci.holepunch_session = NULL;
	ci.rudp_sock = NULL;
	if(reg.psn_account_id[0])
	{
		size_t n = sizeof(ci.psn_account_id) + 4;
		uint8_t tmp[sizeof(ci.psn_account_id) + 4];
		if(chiaki_base64_decode(reg.psn_account_id, strlen(reg.psn_account_id), tmp, &n) == CHIAKI_ERR_SUCCESS && n == sizeof(ci.psn_account_id))
			memcpy(ci.psn_account_id, tmp, sizeof(ci.psn_account_id));
	}
	ci.packet_loss_max = 0.05;
	ci.enable_idr_on_fec_failure = true;

	LOGI("run", "Stream settings: %ux%u@%u, %u kbps, %s%s, audio dropped", ci.video_profile.width, ci.video_profile.height,
			ci.video_profile.max_fps, ci.video_profile.bitrate, chiaki_codec_name(codec), no_video ? " (--no-video: video dropped too)" : "");

	ChiakiErrorCode err = chiaki_session_init(&ctx->session, &ci, &log);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGE("run", "chiaki_session_init failed: %s (cannot resolve console address %s?)", chiaki_error_string(err), host);
		rc = 1;
		goto cleanup;
	}
	session_ok = true;
	chiaki_session_set_event_cb(&ctx->session, event_cb, ctx);
	if(video_ok)
		chiaki_session_set_video_sample_cb(&ctx->session, video_sample_cb, &video);

	ControlConfig cc;
	memset(&cc, 0, sizeof(cc));
	cc.cmd_port = (uint16_t)cmd_port;
	cc.telem_port = (uint16_t)telem_port;
	cc.arb.allow_buttons = allow_buttons;
	cc.arb.intercept_buttons = intercept_buttons;
	cc.arb.human_deadzone = (int32_t)human_deadzone;
	cc.arb.merge_gas = merge_gas;
	cc.arb.watchdog_ns = (uint64_t)watchdog_ms * NS_PER_MS;
	cc.keepalive.idle_ns = (uint64_t)keepalive_s * NS_PER_S;
	cc.keepalive.pulse_ns = 150 * NS_PER_MS;
	cc.keepalive.amp = 9830; /* ≈ 0.3 */
	cc.arb.hold_ns = (uint64_t)RPB_OVERRIDE_HOLD_MS * NS_PER_MS;
	cc.use_gamepad = !no_gamepad;
	cc.log_commands = false;
	cc.max_update_hz = 120.0;
	cc.tick_us = 2000;
	cc.telem_period_us = 10000;
	cc.apply = apply_to_ps5;
	cc.apply_user = ctx;
	cc.session_connected = &ctx->connected;
	cc.video = no_video ? NULL : &vstats;
	cc.ring = ring_ok ? &ring : NULL;

	/* The controller must be initialized on the main thread (SDL / GameController.framework) */
	if(!no_gamepad)
		gamepad_ok = gamepad_init();

	if(!control_start(control, &cc))
	{
		rc = 1;
		goto cleanup;
	}
	control_ok = true;

	err = chiaki_session_start(&ctx->session);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		LOGE("run", "chiaki_session_start failed: %s", chiaki_error_string(err));
		rc = 1;
		goto cleanup;
	}
	LOGI("run", "Connecting... (Ctrl-C to stop)");

	uint64_t next_video_check = mono_ns() + 5 * NS_PER_S;
	uint32_t last_frames = 0;
	int stalled_checks = 0;
	while(!g_stop_requested && !atomic_load(&ctx->quit))
	{
		if(gamepad_ok)
		{
			gamepad_pump();
			sleep_ms(1);
		}
		else
			sleep_ms(5);

		if(atomic_exchange(&ctx->pin_requested, false))
		{
			bool incorrect = atomic_load(&ctx->pin_incorrect);
			if(login_pin && !incorrect)
			{
				LOGI("session", "Console asked for the login passcode; sending the configured --login-pin");
				chiaki_session_set_login_pin(&ctx->session, (const uint8_t *)login_pin, strlen(login_pin));
			}
			else
			{
				if(incorrect)
					LOGE("session", "Wrong login passcode.");
				LOGE("session", "The PS5 asks for the login passcode (the user's 4-digit console passcode, not the registration PIN). "
						"Re-run with --login-pin 1234, set \"login_pin\" in the registration file, or turn the passcode off on the PS5: Settings -> Users and Accounts -> Login Settings -> Login Passcode.");
				rc = RP_EXIT_LOGIN_PIN; /* Will not resolve by itself: the outer run_bridge.sh backs off on this exit code instead of hitting the PS5 every 3 s */
				break;
			}
		}

		uint64_t now = mono_ns();
		if(video_ok && now >= next_video_check)
		{
			uint32_t f = atomic_load(&vstats.frames);
			if(atomic_load(&ctx->connected) && f == last_frames)
			{
				LOGW("video", "No new frame in 5 s (%u decoded so far)", f);
				/* 2026-12-22: a short network change on the Mac (DHCP renewal or Wi-Fi re-association) made every send fail with
				 * "Can't assign requested address"; the session never recovered and never ended, so run_bridge.sh did not reconnect
				 * and the picture stood still until rpbridge was killed by hand (twice in 15 minutes, the game driving on unseen).
				 * The console streams all the time, paused map and menus included, so 15 s without a picture is a dead session. */
				if(++stalled_checks >= 3)
				{
					LOGE("video", "No new frame for 15 s: the session is dead; exiting so that run_bridge.sh reconnects");
					rc = 2;
					break;
				}
			}
			else
				stalled_checks = 0;
			last_frames = f;
			next_video_check = now + 5 * NS_PER_S;
		}
	}

cleanup:
	/* 1) Stop the control loop: before exiting it outputs a neutral state and sends the final telemetry record */
	if(control_ok)
		control_stop(control);
	else if(session_ok)
	{
		ChiakiControllerState idle;
		chiaki_controller_state_set_idle(&idle);
		chiaki_session_set_controller_state(&ctx->session, &idle);
	}
	/* 2) Give the feedback sender time to send the neutral state (button/trigger history events are resent at 20/50/100/200 ms) */
	if(session_ok && atomic_load(&ctx->connected))
	{
		LOGI("run", "Sent neutral state; waiting 250 ms for the console to receive it...");
		sleep_ms(250);
	}
	/* 3) Shut the session down cleanly */
	if(session_ok)
	{
		if(!atomic_load(&ctx->quit))
			LOGI("run", "Stopping session...");
		chiaki_session_stop(&ctx->session);
		chiaki_session_join(&ctx->session);
		ChiakiQuitReason qr = (ChiakiQuitReason)atomic_load(&ctx->quit_reason);
		if(rc == 0 && !g_stop_requested && chiaki_quit_reason_is_error(qr))
			rc = 2;
		chiaki_session_fini(&ctx->session);
	}
	if(video_ok)
		video_fini(&video);
	if(ring_ok)
		shm_ring_close(&ring, true);
	if(gamepad_ok)
		gamepad_shutdown();
	pthread_mutex_destroy(&ctx->mu);
	free(ctx);
	free(control);
	LOGI("run", "Finished (exit %d)", rc);
	return rc;
}
