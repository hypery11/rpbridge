// rpbridge selftest: no PS5 needed. Writes synthetic 1280x720 NV12 frames at 60 fps (moving pattern + frame counter)
// and runs exactly the same UDP / telemetry / arbitration / controller code as run; "send to PS5" actions are logged instead.
// The Python side uses it for end-to-end tests (tests/test_selftest_interop.py).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"

#include "control.h"
#include "gamepad.h"
#include "log.h"
#include "shm_ring.h"
#include "util.h"

#include <getopt.h>
#include <pthread/qos.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Synthetic frames ---------------- */

/* 3x5 bitmap digits */
static const uint16_t k_digits[10] = {
	0x7B6F, /* 0: 111 101 101 101 111 */
	0x2C97, /* 1: 010 110 010 010 111 */
	0x73E7, /* 2: 111 001 111 100 111 */
	0x73CF, /* 3: 111 001 111 001 111 */
	0x5BC9, /* 4: 101 101 111 001 001 */
	0x79CF, /* 5: 111 100 111 001 111 */
	0x79EF, /* 6: 111 100 111 101 111 */
	0x7249, /* 7: 111 001 010 010 010 */
	0x7BEF, /* 8: 111 101 111 101 111 */
	0x7BCF, /* 9: 111 101 111 001 111 */
};

static void draw_rect_y(uint8_t *y, int w, int h, int x0, int y0, int rw, int rh, uint8_t val)
{
	if(x0 < 0) { rw += x0; x0 = 0; }
	if(y0 < 0) { rh += y0; y0 = 0; }
	if(x0 + rw > w) rw = w - x0;
	if(y0 + rh > h) rh = h - y0;
	if(rw <= 0 || rh <= 0)
		return;
	for(int r = y0; r < y0 + rh; r++)
		memset(y + (size_t)r * (size_t)w + x0, val, (size_t)rw);
}

static void draw_number(uint8_t *y, int w, int h, int x0, int y0, int scale, uint32_t number)
{
	char s[16];
	int n = snprintf(s, sizeof(s), "%u", number);
	/* black background */
	draw_rect_y(y, w, h, x0 - scale, y0 - scale, n * 4 * scale + scale, 7 * scale, 16);
	for(int i = 0; i < n; i++)
	{
		uint16_t bits = k_digits[s[i] - '0'];
		for(int row = 0; row < 5; row++)
			for(int col = 0; col < 3; col++)
				if(bits & (1u << (14 - (row * 3 + col))))
					draw_rect_y(y, w, h, x0 + (i * 4 + col) * scale, y0 + row * scale, scale, scale, 235);
	}
}

static void render_frame(uint8_t *y, uint8_t *uv, int w, int h, uint32_t t)
{
	/* background: diagonal gradient moving right */
	for(int r = 0; r < h; r++)
	{
		uint8_t *row = y + (size_t)r * (size_t)w;
		uint32_t off = t * 4u + (uint32_t)r / 2u;
		for(int c = 0; c < w; c++)
			row[c] = (uint8_t)(32u + ((uint32_t)c + off) % 192u);
	}
	/* 8 colored vertical bars (UV) */
	static const uint8_t bars[8][2] = {
		{ 128, 128 }, { 44, 142 }, { 156, 44 }, { 72, 58 }, { 184, 198 }, { 100, 212 }, { 212, 114 }, { 128, 128 },
	};
	for(int r = 0; r < h / 2; r++)
	{
		uint8_t *row = uv + (size_t)r * (size_t)w;
		for(int c = 0; c < w / 2; c++)
		{
			int b = (c * 16 / w) & 7;
			row[2 * c] = bars[b][0];
			row[2 * c + 1] = bars[b][1];
		}
	}
	/* white square moving back and forth horizontally */
	int span = w - h / 6;
	int pos = (int)((t * 8u) % (uint32_t)(2 * span));
	if(pos > span)
		pos = 2 * span - pos;
	draw_rect_y(y, w, h, pos, h / 2 - h / 12, h / 6, h / 6, 235);
	/* frame counter */
	draw_number(y, w, h, w / 40, h / 24, h / 45, t);
}

typedef struct {
	ShmRing *ring;
	VideoStats *stats;
	int w, h;
	double fps;
	atomic_bool stop;
	pthread_t thread;
} Generator;

static void *generator_thread(void *arg)
{
	Generator *g = arg;
	pthread_setname_np("rpbridge-selftest-gen");
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	const uint64_t period = (uint64_t)(1e9 / g->fps);
	uint64_t t0 = mono_ns(), next = t0;
	uint64_t win_t0 = t0, log_t0 = t0;
	uint32_t win_frames = 0, log_frames = 0, frame = 0, skipped = 0;
	double render_sum = 0, render_max = 0;
	size_t need = (size_t)g->w * (size_t)g->h * 3 / 2;
	while(!atomic_load(&g->stop))
	{
		sleep_until_ns(next);
		uint64_t ts = mono_ns();
		size_t cap = 0;
		uint8_t *dst = shm_ring_begin(g->ring, &cap);
		if(need > cap)
		{
			shm_ring_abort(g->ring);
			LOGE("selftest", "Frame too large");
			break;
		}
		frame++;
		render_frame(dst, dst + (size_t)g->w * (size_t)g->h, g->w, g->h, frame);
		uint64_t t_cap = mono_ns(); /* time the frame becomes "available" */
		shm_ring_commit(g->ring, (uint32_t)g->w, (uint32_t)g->h, RPB_FMT_NV12, (uint32_t)g->w, (uint32_t)g->w,
				(uint32_t)need, t_cap, ts, frame, 0);
		double rms = (double)(t_cap - ts) / 1e6;
		render_sum += rms;
		if(rms > render_max)
			render_max = rms;

		atomic_store(&g->stats->frames, frame);
		atomic_store(&g->stats->last_frame_t_ns, t_cap);
		atomic_store(&g->stats->wh, ((uint32_t)g->w << 16) | (uint32_t)g->h);
		win_frames++;
		log_frames++;
		uint64_t now = mono_ns();
		if(now - win_t0 >= NS_PER_S)
		{
			atomic_store(&g->stats->fps_x100, (uint32_t)((double)win_frames * 1e11 / (double)(now - win_t0) + 0.5));
			win_t0 = now;
			win_frames = 0;
		}
		if(now - log_t0 >= 5 * NS_PER_S)
		{
			double dt = (double)(now - log_t0) / 1e9;
			LOGI("selftest", "Synthetic frames %.2f fps (%.1f s: %u frames, %dx%d NV12, %u skipped); render avg %.2f / max %.2f ms",
					log_frames / dt, dt, log_frames, g->w, g->h, skipped, render_sum / log_frames, render_max);
			log_t0 = now;
			log_frames = 0;
			skipped = 0;
			render_sum = render_max = 0;
		}
		next += period;
		if(now > next + period)
		{
			/* more than one frame behind: jump straight to the next time slot */
			uint64_t behind = (now - next) / period;
			skipped += (uint32_t)behind;
			next += behind * period;
		}
	}
	return NULL;
}

/* ---------------- Simulated "send to PS5" ---------------- */

typedef struct {
	uint64_t count;
	uint64_t last_log_ns;
	uint32_t suppressed;
} SimSink;

static void apply_log(const rpb_pad_t *pad, ArbSource source, void *user)
{
	SimSink *s = user;
	s->count++;
	uint64_t now = mono_ns();
	/* at most 10 lines per second, so continuous stick changes do not flood the log */
	if(rp_log_verbosity() < 1 && s->last_log_ns && now - s->last_log_ns < 100 * NS_PER_MS)
	{
		s->suppressed++;
		return;
	}
	char extra[48] = "";
	if(s->suppressed)
		snprintf(extra, sizeof(extra), " (%u intermediate changes skipped)", s->suppressed);
	s->suppressed = 0;
	s->last_log_ns = now;
	LOGI("ps5-sim", "Output #%llu [%s] btn=0x%04x lx=%d ly=%d rx=%d ry=%d l2=%u r2=%u%s", (unsigned long long)s->count,
			arb_source_name(source), pad->buttons, pad->lx, pad->ly, pad->rx, pad->ry, pad->l2, pad->r2, extra);
}

static void usage(void)
{
	fprintf(stderr,
		"Usage: rpbridge selftest [--seconds N] [--shm NAME] [--cmd-port N] [--telem-port N]\n"
		"                         [--allow-buttons MASK] [--no-gamepad] [--watchdog-ms N] [--fps F] [-v]\n"
		"  No PS5 needed: writes synthetic 1280x720 NV12 frames (60 fps) and runs the same UDP/telemetry/arbitration/gamepad code as run.\n"
		"  --seconds N   Stop after N seconds (default 0 = run until Ctrl-C)\n"
		"  --shm NAME    Shared memory name (default /rpb_frames; use another name for tests)\n"
		"  --cmd-port N  Command UDP port (default 47001)   --telem-port N  Telemetry UDP port (default 47002)\n");
}

int cmd_selftest(int argc, char **argv)
{
	double seconds = 0, fps = 60.0;
	const char *shm_name = RPB_SHM_DEFAULT_NAME;
	long cmd_port = RPB_CMD_PORT, telem_port = RPB_TELEM_PORT, watchdog_ms = RPB_WATCHDOG_MS;
	uint32_t allow_buttons = 0;
	bool no_gamepad = false;
	int w = 1280, h = 720;

	enum { O_SEC = 1000, O_SHM, O_CMD, O_TELEM, O_ALLOW, O_NOPAD, O_WD, O_FPS };
	static const struct option opts[] = {
		{ "seconds", required_argument, NULL, O_SEC },
		{ "shm", required_argument, NULL, O_SHM },
		{ "cmd-port", required_argument, NULL, O_CMD },
		{ "telem-port", required_argument, NULL, O_TELEM },
		{ "allow-buttons", required_argument, NULL, O_ALLOW },
		{ "no-gamepad", no_argument, NULL, O_NOPAD },
		{ "watchdog-ms", required_argument, NULL, O_WD },
		{ "fps", required_argument, NULL, O_FPS },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'H' },
		{ 0 }
	};
	optind = 1;
	optreset = 1;
	int ch;
	while((ch = getopt_long(argc, argv, "v", opts, NULL)) != -1)
	{
		switch(ch)
		{
			case O_SEC:
				if(!parse_double(optarg, &seconds) || seconds < 0) { fprintf(stderr, "Invalid --seconds\n"); return 2; }
				break;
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
			case O_NOPAD: no_gamepad = true; break;
			case O_WD:
				if(!parse_int_range(optarg, 10, 5000, &watchdog_ms)) { fprintf(stderr, "--watchdog-ms must be 10-5000\n"); return 2; }
				break;
			case O_FPS:
				if(!parse_double(optarg, &fps) || fps < 1 || fps > 240) { fprintf(stderr, "--fps must be 1-240\n"); return 2; }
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
	LOGI("selftest", "rpbridge " RPBRIDGE_VERSION " selftest: %dx%d NV12 @ %.0f fps -> %s%s", w, h, fps, shm_name,
			seconds > 0 ? "" : " (Ctrl-C to stop)");

	static ShmRing ring;
	if(!shm_ring_create(&ring, shm_name, RPB_SHM_DEFAULT_MAX_W, RPB_SHM_DEFAULT_MAX_H, RPB_SHM_DEFAULT_SLOTS, "selftest"))
		return 1;

	static VideoStats vstats;
	video_stats_init(&vstats);
	static atomic_bool session_flag;
	atomic_init(&session_flag, true); /* the simulator sets TEL_SESSION too */
	static SimSink sink;
	memset(&sink, 0, sizeof(sink));

	bool gamepad_ok = false;
	if(!no_gamepad)
	{
		gamepad_ok = gamepad_init();
		GamepadState gs;
		gamepad_snapshot(&gs);
		if(!gs.present)
			LOGI("selftest", "No physical gamepad (human = all 0, output neutral); connect one to test human override");
	}

	ControlConfig cc;
	memset(&cc, 0, sizeof(cc));
	cc.cmd_port = (uint16_t)cmd_port;
	cc.telem_port = (uint16_t)telem_port;
	cc.arb.allow_buttons = allow_buttons;
	cc.arb.watchdog_ns = (uint64_t)watchdog_ms * NS_PER_MS;
	cc.arb.hold_ns = (uint64_t)RPB_OVERRIDE_HOLD_MS * NS_PER_MS;
	cc.use_gamepad = gamepad_ok;
	cc.log_commands = true;
	cc.max_update_hz = 120.0;
	cc.tick_us = 2000;
	cc.telem_period_us = 10000;
	cc.apply = apply_log;
	cc.apply_user = &sink;
	cc.session_connected = &session_flag;
	cc.video = &vstats;
	cc.ring = &ring;

	static Control control;
	if(!control_start(&control, &cc))
	{
		if(gamepad_ok)
			gamepad_shutdown();
		shm_ring_close(&ring, true);
		return 1;
	}

	static Generator gen;
	memset(&gen, 0, sizeof(gen));
	gen.ring = &ring;
	gen.stats = &vstats;
	gen.w = w;
	gen.h = h;
	gen.fps = fps;
	atomic_init(&gen.stop, false);
	if(pthread_create(&gen.thread, NULL, generator_thread, &gen) != 0)
	{
		LOGE("selftest", "Cannot create the frame thread");
		control_stop(&control);
		shm_ring_close(&ring, true);
		return 1;
	}

	uint64_t t_end = seconds > 0 ? mono_ns() + (uint64_t)(seconds * 1e9) : UINT64_MAX;
	while(!g_stop_requested && mono_ns() < t_end)
	{
		if(gamepad_ok)
		{
			gamepad_pump();
			sleep_ms(1);
		}
		else
			sleep_ms(5);
	}

	atomic_store(&gen.stop, true);
	pthread_join(gen.thread, NULL);
	control_stop(&control);
	shm_ring_close(&ring, true);
	if(gamepad_ok)
		gamepad_shutdown();
	LOGI("selftest", "Done: wrote %u frames, %llu simulated outputs", atomic_load(&vstats.frames), (unsigned long long)sink.count);
	return 0;
}
