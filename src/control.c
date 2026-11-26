// Control loop implementation.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "control.h"

#include "gamepad.h"
#include "log.h"
#include "util.h"

#include <errno.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <unistd.h>

void video_stats_init(VideoStats *v)
{
	atomic_init(&v->frames, 0);
	atomic_init(&v->last_frame_t_ns, 0);
	atomic_init(&v->wh, 0);
	atomic_init(&v->fps_x100, 0);
}

/* Simple token bucket so that abnormal input cannot flood the log. */
typedef struct {
	double tokens;
	uint64_t last_ns;
	uint32_t suppressed;
} RateLimiter;

static bool rl_allow(RateLimiter *rl, uint64_t now, double per_s, double burst)
{
	if(rl->last_ns == 0)
		rl->tokens = burst;
	else
		rl->tokens += (double)(now - rl->last_ns) / 1e9 * per_s;
	if(rl->tokens > burst)
		rl->tokens = burst;
	rl->last_ns = now;
	if(rl->tokens >= 1.0)
	{
		rl->tokens -= 1.0;
		return true;
	}
	rl->suppressed++;
	return false;
}

static void fmt_cmd_flags(uint16_t flags, char *buf, size_t n)
{
	buf[0] = '\0';
	if(flags & RPB_CMD_AUTOPILOT)
		strlcat(buf, "AUTOPILOT", n);
	if(flags & RPB_CMD_ESTOP)
	{
		if(buf[0])
			strlcat(buf, "|", n);
		strlcat(buf, "ESTOP", n);
	}
	uint16_t other = flags & (uint16_t)~(RPB_CMD_AUTOPILOT | RPB_CMD_ESTOP);
	if(other)
	{
		char t[16];
		snprintf(t, sizeof(t), "%s0x%x", buf[0] ? "|" : "", other);
		strlcat(buf, t, n);
	}
	if(!buf[0])
		strlcpy(buf, "0", n);
}

static void fmt_pad(const rpb_pad_t *p, char *buf, size_t n)
{
	snprintf(buf, n, "btn=0x%04x lx=%d ly=%d rx=%d ry=%d l2=%u r2=%u",
			p->buttons, p->lx, p->ly, p->rx, p->ry, p->l2, p->r2);
}

static bool cmd_same_content(const rpb_cmd_t *a, const rpb_cmd_t *b)
{
	return a->flags == b->flags && a->buttons == b->buttons && a->lx == b->lx && a->ly == b->ly
		&& a->rx == b->rx && a->ry == b->ry && a->l2 == b->l2 && a->r2 == b->r2;
}

static rpb_pad_t cmd_pad(const rpb_cmd_t *c)
{
	rpb_pad_t p;
	memset(&p, 0, sizeof(p));
	p.buttons = c->buttons;
	p.lx = c->lx;
	p.ly = c->ly;
	p.rx = c->rx;
	p.ry = c->ry;
	p.l2 = c->l2;
	p.r2 = c->r2;
	return p;
}

typedef struct {
	bool have_cmd;
	rpb_cmd_t cmd;
	uint64_t cmd_recv_ns;
	rpb_pad_t sent_pad;
	ArbSource sent_src;
	uint64_t last_apply_ns;
	bool pending;
	uint32_t telem_seq;
} LoopState;

static void send_telemetry(Control *c, LoopState *ls, const ArbOutput *out, const GamepadState *gp, uint64_t now)
{
	rpb_telem_t t;
	memset(&t, 0, sizeof(t));
	t.magic = RPB_TELEM_MAGIC;
	t.version = RPB_PROTOCOL_VERSION;
	uint16_t flags = 0;
	if(c->cfg.session_connected && atomic_load(c->cfg.session_connected))
		flags |= RPB_TEL_SESSION;
	if(gp->present)
		flags |= RPB_TEL_GAMEPAD;
	if(out->human_active)
		flags |= RPB_TEL_OVERRIDE;
	if(out->watchdog)
		flags |= RPB_TEL_WATCHDOG;
	if(ls->sent_src == ARB_SRC_AUTOPILOT)
		flags |= RPB_TEL_AP_OUTPUT;
	if(out->estop)
		flags |= RPB_TEL_ESTOP;
	if(out->gas_override)
		flags |= RPB_TEL_GAS_OVERRIDE;
	t.flags = flags;
	t.seq = ++ls->telem_seq;
	t.t_ns = now;
	if(ls->have_cmd)
	{
		t.last_cmd_seq = ls->cmd.seq;
		uint64_t age_us = now > ls->cmd_recv_ns ? (now - ls->cmd_recv_ns) / 1000 : 0;
		t.last_cmd_age_us = age_us >= 0xFFFFFFFFull ? 0xFFFFFFFEu : (uint32_t)age_us;
	}
	else
	{
		t.last_cmd_seq = 0;
		t.last_cmd_age_us = 0xFFFFFFFFu;
	}
	if(gp->present)
		t.human = gp->pad;
	t.human.reserved = 0;
	t.output = ls->sent_pad;
	t.output.reserved = 0;
	if(c->cfg.video)
	{
		t.frames_decoded = atomic_load(&c->cfg.video->frames);
		t.last_frame_t_ns = atomic_load(&c->cfg.video->last_frame_t_ns);
		uint32_t wh = atomic_load(&c->cfg.video->wh);
		t.video_width = (uint16_t)(wh >> 16);
		t.video_height = (uint16_t)(wh & 0xffff);
		uint32_t fps = atomic_load(&c->cfg.video->fps_x100);
		/* report 0 fps if there has been no new frame for more than 2 s, to avoid showing a stale number */
		if(t.last_frame_t_ns == 0 || (now > t.last_frame_t_ns && now - t.last_frame_t_ns > 2 * NS_PER_S))
			fps = 0;
		t.decode_fps_x100 = (uint16_t)(fps > 0xffff ? 0xffff : fps);
	}
	telem_sender_send(&c->tx, &t);
}

static void do_apply(Control *c, LoopState *ls, const rpb_pad_t *pad, ArbSource src, uint64_t now)
{
	c->cfg.apply(pad, src, c->cfg.apply_user);
	ls->sent_pad = *pad;
	ls->sent_src = src;
	ls->last_apply_ns = now;
	ls->pending = false;
	c->apply_count++;
}

static void *control_thread(void *arg)
{
	Control *c = arg;
	pthread_setname_np("rpbridge-control");
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

	const uint64_t tick_ns = (uint64_t)c->cfg.tick_us * 1000;
	const uint64_t telem_ns = (uint64_t)c->cfg.telem_period_us * 1000;
	const uint64_t min_apply_ns = (uint64_t)(1e9 / c->cfg.max_update_hz);
	const uint64_t hb_ns = 50 * NS_PER_MS; /* heartbeat 20 Hz (the protocol requires >= 10 Hz) */
	const uint64_t stats_ns = (c->cfg.log_commands ? 1 : 5) * NS_PER_S;

	LoopState ls;
	memset(&ls, 0, sizeof(ls));
	ls.sent_src = ARB_SRC_NEUTRAL;

	ArbState arb;
	arbiter_init(&arb);
	ArbOutput out;
	memset(&out, 0, sizeof(out));
	KeepaliveState ka;
	GamepadState gp;
	memset(&gp, 0, sizeof(gp));

	/* explicitly output the neutral state right at the start */
	uint64_t now = mono_ns();
	rpb_pad_t neutral;
	memset(&neutral, 0, sizeof(neutral));
	do_apply(c, &ls, &neutral, ARB_SRC_NEUTRAL, now);
	keepalive_init(&ka, now);

	uint64_t next_tick = now + tick_ns, next_telem = now, next_hb = now, next_stats = now + stats_ns;
	uint64_t last_iter_ns = now, max_gap_ns = 0, iters = 0;
	uint64_t stats_t0 = now, stats_cmds = 0, stats_invalid0 = 0, stats_apply0 = c->apply_count, stats_telem0 = 0;
	double lat_sum_ms = 0, lat_max_ms = 0;
	uint64_t lat_n = 0;

	ArbSource prev_src = ARB_SRC_NEUTRAL;
	bool prev_override = false, prev_watchdog = false, prev_estop = false, prev_gamepad = false;
	RateLimiter rl_arb = { 0 }, rl_cmd = { 0 };
	rpb_cmd_t last_logged_cmd;
	bool have_logged_cmd = false;

	while(!atomic_load(&c->stop))
	{
		/* wait until the next tick, the next telemetry time, or the time a pending output may be sent */
		uint64_t deadline = next_tick;
		if(next_telem < deadline)
			deadline = next_telem;
		if(ls.pending && ls.last_apply_ns + min_apply_ns < deadline)
			deadline = ls.last_apply_ns + min_apply_ns;
		now = mono_ns();
		if(deadline > now)
		{
			uint64_t d = deadline - now;
			struct timespec ts = { (time_t)(d / NS_PER_S), (long)(d % NS_PER_S) };
			struct kevent ev;
			int r = kevent(c->kq, NULL, 0, &ev, 1, &ts);
			(void)r;
		}
		now = mono_ns();
		iters++;
		if(now - last_iter_ns > max_gap_ns)
			max_gap_ns = now - last_iter_ns;
		last_iter_ns = now;

		/* 1) receive commands */
		rpb_cmd_t cmd;
		if(cmd_receiver_drain(&c->rx, &cmd))
		{
			ls.have_cmd = true;
			ls.cmd = cmd;
			ls.cmd_recv_ns = now;
			c->cmd_count++;
			stats_cmds++;
			if(cmd.t_send_ns && cmd.t_send_ns <= now)
			{
				double lat = (double)(now - cmd.t_send_ns) / 1e6;
				if(lat < 1000.0)
				{
					lat_sum_ms += lat;
					lat_n++;
					if(lat > lat_max_ms)
						lat_max_ms = lat;
				}
			}
			if(c->cfg.log_commands)
			{
				bool changed = !have_logged_cmd || !cmd_same_content(&cmd, &last_logged_cmd);
				if(rp_log_verbosity() >= 1 || (changed && rl_allow(&rl_cmd, now, 20, 20)))
				{
					char fb[48], pb[96];
					rpb_pad_t p = cmd_pad(&cmd);
					fmt_cmd_flags(cmd.flags, fb, sizeof(fb));
					fmt_pad(&p, pb, sizeof(pb));
					LOGI("cmd", "seq=%u flags=%s %s", cmd.seq, fb, pb);
					last_logged_cmd = cmd;
					have_logged_cmd = true;
				}
			}
		}

		/* 2) human input */
		if(c->cfg.use_gamepad)
			gamepad_snapshot(&gp);

		/* 3) arbitration */
		ArbInput in;
		memset(&in, 0, sizeof(in));
		in.now_ns = now;
		in.gamepad_present = gp.present;
		in.human = gp.pad;
		in.have_cmd = ls.have_cmd;
		in.cmd_flags = ls.cmd.flags;
		in.cmd_pad = cmd_pad(&ls.cmd);
		in.cmd_recv_ns = ls.cmd_recv_ns;
		arbiter_step(&arb, &c->cfg.arb, &in, &out);
		/* 3b) keep awake: fully neutral for a long time -> a very small left-stick wiggle (no button presses), to keep the PS5 from going to sleep */
		bool ka_started = false;
		if(keepalive_step(&ka, &c->cfg.keepalive, now, &out.pad, &ka_started) && ka_started)
			LOGI("keepalive", "No input for %.0f s -> nudging the left stick to keep the PS5 awake (#%llu)",
					(double)c->cfg.keepalive.idle_ns / 1e9, (unsigned long long)ka.count);

		/* 4) output: send only on change, coalesced to <= max_update_hz */
		if(!pad_equal(&out.pad, &ls.sent_pad))
		{
			if(now - ls.last_apply_ns >= min_apply_ns)
				do_apply(c, &ls, &out.pad, out.source, now);
			else
				ls.pending = true;
		}
		else
		{
			ls.sent_src = out.source; /* values identical, only update the source tag */
			ls.pending = false;
		}

		/* 5) state-change log */
		if(out.source != prev_src || out.human_active != prev_override || out.watchdog != prev_watchdog
			|| out.estop != prev_estop || gp.present != prev_gamepad)
		{
			if(rl_allow(&rl_arb, now, 20, 40))
			{
				char why[160] = "";
				if(out.estop != prev_estop)
					strlcat(why, out.estop ? ", ESTOP engaged" : ", ESTOP cleared", sizeof(why));
				if(out.watchdog != prev_watchdog)
				{
					char t[96];
					if(out.watchdog)
						snprintf(t, sizeof(t), ", watchdog tripped (no AUTOPILOT command for %.1f ms)",
								(double)(now - ls.cmd_recv_ns) / 1e6);
					else
						snprintf(t, sizeof(t), ", watchdog cleared");
					strlcat(why, t, sizeof(why));
				}
				if(out.human_active != prev_override)
					strlcat(why, out.human_active ? ", human override" : ", human override ended (after 500 ms hold)", sizeof(why));
				if(gp.present != prev_gamepad)
					strlcat(why, gp.present ? ", gamepad connected" : ", gamepad disconnected", sizeof(why));
				char pb[96];
				fmt_pad(&out.pad, pb, sizeof(pb));
				LOGI("arb", "%s -> %s%s%s | %s", arb_source_name(prev_src), arb_source_name(out.source),
						why[0] ? ":" : "", why[0] ? why + 1 : "", pb);
			}
			prev_src = out.source;
			prev_override = out.human_active;
			prev_watchdog = out.watchdog;
			prev_estop = out.estop;
			prev_gamepad = gp.present;
		}

		/* 6) telemetry ~100 Hz */
		if(now >= next_telem)
		{
			send_telemetry(c, &ls, &out, &gp, now);
			next_telem += telem_ns;
			if(next_telem <= now)
				next_telem = now + telem_ns;
		}

		/* 7) shared-memory heartbeat */
		if(c->cfg.ring && now >= next_hb)
		{
			shm_ring_heartbeat(c->cfg.ring);
			next_hb = now + hb_ns;
		}

		if(now >= next_tick)
		{
			next_tick += tick_ns;
			if(next_tick <= now)
				next_tick = now + tick_ns;
		}

		/* 8) periodic stats */
		if(now >= next_stats)
		{
			double dt = (double)(now - stats_t0) / 1e9;
			uint64_t invalid = c->rx.rx_invalid - stats_invalid0;
			uint64_t applies = c->apply_count - stats_apply0;
			uint64_t telems = c->tx.tx_packets - stats_telem0;
			if(stats_cmds || rp_log_verbosity() >= 1 || c->cfg.log_commands)
			{
				char lat[64] = "-";
				if(lat_n)
					snprintf(lat, sizeof(lat), "avg %.3f ms / max %.3f ms", lat_sum_ms / (double)lat_n, lat_max_ms);
				LOGI("ctrl", "%.1f s: %llu commands (%.1f/s, %llu invalid), %llu outputs, %llu telemetry packets, loop %.0f Hz (max gap %.2f ms), UDP latency %s%s",
						dt, (unsigned long long)stats_cmds, (double)stats_cmds / dt, (unsigned long long)invalid,
						(unsigned long long)applies, (unsigned long long)telems, (double)iters / dt,
						(double)max_gap_ns / 1e6, lat, rl_cmd.suppressed ? " (some command logs suppressed)" : "");
			}
			rl_cmd.suppressed = 0;
			stats_t0 = now;
			stats_cmds = 0;
			stats_invalid0 = c->rx.rx_invalid;
			stats_apply0 = c->apply_count;
			stats_telem0 = c->tx.tx_packets;
			iters = 0;
			max_gap_ns = 0;
			lat_sum_ms = lat_max_ms = 0;
			lat_n = 0;
			next_stats = now + stats_ns;
		}
	}

	/* shutdown: explicitly send the neutral state, then send one last telemetry packet */
	now = mono_ns();
	do_apply(c, &ls, &neutral, ARB_SRC_NEUTRAL, now);
	memset(&out, 0, sizeof(out));
	send_telemetry(c, &ls, &out, &gp, now);
	LOGI("ctrl", "Control loop stopped: sent neutral output (%llu commands received, %llu outputs)",
			(unsigned long long)c->cmd_count, (unsigned long long)c->apply_count);
	return NULL;
}

bool control_start(Control *c, const ControlConfig *cfg)
{
	memset(c, 0, sizeof(*c));
	c->cfg = *cfg;
	if(c->cfg.max_update_hz <= 0)
		c->cfg.max_update_hz = 120.0;
	if(c->cfg.tick_us == 0)
		c->cfg.tick_us = 2000;
	if(c->cfg.telem_period_us == 0)
		c->cfg.telem_period_us = 10000;
	atomic_init(&c->stop, false);
	c->kq = -1;
	c->rx.fd = -1;
	c->tx.fd = -1;

	if(!cmd_receiver_open(&c->rx, cfg->cmd_port))
		return false;
	if(!telem_sender_open(&c->tx, cfg->telem_port))
	{
		cmd_receiver_close(&c->rx);
		return false;
	}
	c->kq = kqueue();
	if(c->kq < 0)
	{
		LOGE("ctrl", "kqueue() failed: %s", strerror(errno));
		cmd_receiver_close(&c->rx);
		telem_sender_close(&c->tx);
		return false;
	}
	struct kevent kev;
	EV_SET(&kev, c->rx.fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
	if(kevent(c->kq, &kev, 1, NULL, 0, NULL) != 0)
	{
		LOGE("ctrl", "kevent registration failed: %s", strerror(errno));
		close(c->kq);
		cmd_receiver_close(&c->rx);
		telem_sender_close(&c->tx);
		return false;
	}
	if(pthread_create(&c->thread, NULL, control_thread, c) != 0)
	{
		LOGE("ctrl", "Cannot create the control thread");
		close(c->kq);
		cmd_receiver_close(&c->rx);
		telem_sender_close(&c->tx);
		return false;
	}
	c->running = true;
	LOGI("ctrl", "Commands UDP 127.0.0.1:%u, telemetry -> 127.0.0.1:%u (%.0f Hz), arbitration %.0f Hz, output limit %.0f/s, watchdog %llu ms, button allowlist 0x%04x",
			cfg->cmd_port, cfg->telem_port, 1e6 / c->cfg.telem_period_us, 1e6 / c->cfg.tick_us,
			c->cfg.max_update_hz, (unsigned long long)(cfg->arb.watchdog_ns / NS_PER_MS), cfg->arb.allow_buttons);
	return true;
}

void control_stop(Control *c)
{
	if(!c->running)
		return;
	atomic_store(&c->stop, true);
	pthread_join(c->thread, NULL);
	c->running = false;
	close(c->kq);
	c->kq = -1;
	cmd_receiver_close(&c->rx);
	telem_sender_close(&c->tx);
}
