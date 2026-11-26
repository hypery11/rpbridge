// rpbridge unit tests: arbitration-rule boundary conditions (checked rule by rule against rpb_protocol.h) and registration file load/save.
// Build and run: cmake --build build --target rpbridge_unit_tests && build/rpbridge_unit_tests
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "arbiter.h"
#include "content_fp.h"
#include "keepalive.h"
#include "log.h"
#include "registration.h"
#include "util.h"

#include <chiaki/common.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail = 0, g_pass = 0;

#define CHECK(cond, ...) do { \
	if(cond) g_pass++; \
	else { g_fail++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } \
} while(0)

#define MS (1000000ull)

static ArbConfig cfg(uint32_t allow)
{
	ArbConfig c = { .allow_buttons = allow, .watchdog_ns = RPB_WATCHDOG_MS * MS, .hold_ns = RPB_OVERRIDE_HOLD_MS * MS };
	return c;
}

static ArbInput input(uint64_t now, bool pad, rpb_pad_t human, bool have_cmd, uint16_t flags, rpb_pad_t cmd, uint64_t recv)
{
	ArbInput in;
	memset(&in, 0, sizeof(in));
	in.now_ns = now;
	in.gamepad_present = pad;
	in.human = human;
	in.have_cmd = have_cmd;
	in.cmd_flags = flags;
	in.cmd_pad = cmd;
	in.cmd_recv_ns = recv;
	return in;
}

static rpb_pad_t P(uint32_t b, int lx, int ly, int rx, int ry, int l2, int r2)
{
	rpb_pad_t p = { .buttons = b, .lx = (int16_t)lx, .ly = (int16_t)ly, .rx = (int16_t)rx, .ry = (int16_t)ry, .l2 = (uint8_t)l2, .r2 = (uint8_t)r2 };
	return p;
}

static const rpb_pad_t Z = { 0 };

static void test_thresholds(void)
{
	/* thresholds are strictly greater-than */
	CHECK(!arbiter_pad_active(&Z), "neutral");
	rpb_pad_t p;
	p = P(0, 8192, 0, 0, 0, 0, 0); CHECK(!arbiter_pad_active(&p), "lx 8192 does not count");
	p = P(0, 8193, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "lx 8193 counts");
	p = P(0, -8193, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "lx -8193 counts");
	p = P(0, -32768, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "lx -32768 (abs does not overflow)");
	p = P(0, 0, 16384, 0, 0, 0, 0); CHECK(!arbiter_pad_active(&p), "ly 16384 does not count");
	p = P(0, 0, -16385, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "ly -16385 counts");
	p = P(0, 0, 0, 8192, 0, 0, 0); CHECK(!arbiter_pad_active(&p), "rx 8192 does not count");
	p = P(0, 0, 0, 8193, 0, 0, 0); CHECK(arbiter_pad_active(&p), "rx 8193 counts");
	p = P(0, 0, 0, 0, -8193, 0, 0); CHECK(arbiter_pad_active(&p), "ry -8193 counts (ry threshold is 8192)");
	p = P(0, 0, 0, 0, 8192, 0, 0); CHECK(!arbiter_pad_active(&p), "ry 8192 does not count");
	p = P(0, 0, 0, 0, 0, 30, 30); CHECK(!arbiter_pad_active(&p), "l2/r2 30 does not count");
	p = P(0, 0, 0, 0, 0, 31, 0); CHECK(arbiter_pad_active(&p), "l2 31 counts");
	p = P(0, 0, 0, 0, 0, 0, 31); CHECK(arbiter_pad_active(&p), "r2 31 counts");
	p = P(1u << 15, 0, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "any button counts");
}

static void test_autopilot_and_watchdog(void)
{
	ArbState st;
	arbiter_init(&st);
	ArbConfig c = cfg(0);
	ArbOutput o;
	rpb_pad_t cmd = P(0x9201, 12000, -3000, 5, -5, 17, 200);
	uint64_t t0 = 1000 * MS;

	ArbInput in = input(t0, false, Z, false, 0, Z, 0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_NEUTRAL && pad_equal(&o.pad, &Z) && !o.watchdog && !o.estop && !o.human_active, "no command -> neutral");

	in = input(t0, false, Z, true, RPB_CMD_AUTOPILOT, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	rpb_pad_t want = cmd;
	want.buttons = 0;
	CHECK(o.source == ARB_SRC_AUTOPILOT && pad_equal(&o.pad, &want) && o.ap_fresh, "AUTOPILOT fresh -> output command, buttons masked to 0");

	ArbConfig c1 = cfg(0x1);
	arbiter_step(&st, &c1, &in, &o);
	CHECK(o.pad.buttons == 0x1, "allowlist 0x1 passes only CROSS (got 0x%x)", o.pad.buttons);

	in.now_ns = t0 + 100 * MS; /* age exactly 100 ms: still fresh (<=) */
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.watchdog, "age 100 ms still outputs");
	in.now_ns = t0 + 100 * MS + 1;
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_NEUTRAL && pad_equal(&o.pad, &Z) && o.watchdog, "age > 100 ms -> watchdog, neutral");

	in = input(t0, false, Z, true, 0, cmd, t0); /* AUTOPILOT flag 0 */
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_NEUTRAL && !o.watchdog && !o.ap_fresh, "AUTOPILOT=0 -> neutral, not a watchdog");
	in.now_ns = t0 + 500 * MS;
	arbiter_step(&st, &c, &in, &o);
	CHECK(!o.watchdog, "a stale AUTOPILOT=0 command is not a watchdog either");

	ArbConfig c50 = cfg(0);
	c50.watchdog_ns = 50 * MS;
	in = input(t0 + 51 * MS, false, Z, true, RPB_CMD_AUTOPILOT, cmd, t0);
	arbiter_step(&st, &c50, &in, &o);
	CHECK(o.watchdog && o.source == ARB_SRC_NEUTRAL, "--watchdog-ms 50 takes effect");
}

static void test_estop(void)
{
	ArbState st;
	arbiter_init(&st);
	ArbConfig c = cfg(0xFFFF);
	ArbOutput o;
	rpb_pad_t cmd = P(1, 20000, 0, 0, 0, 0, 255);
	uint64_t t0 = 5000 * MS;
	ArbInput in = input(t0, false, Z, true, RPB_CMD_AUTOPILOT | RPB_CMD_ESTOP, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.estop && o.source == ARB_SRC_NEUTRAL && pad_equal(&o.pad, &Z), "ESTOP (no controller) -> neutral");

	rpb_pad_t human = P(0, 100, -50, 0, 0, 3, 0); /* controller present but below thresholds */
	in = input(t0, true, human, true, RPB_CMD_AUTOPILOT | RPB_CMD_ESTOP, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.estop && o.source == ARB_SRC_HUMAN && pad_equal(&o.pad, &human), "ESTOP (controller present) -> output human");

	in = input(t0 + 10 * 1000 * MS, false, Z, true, RPB_CMD_ESTOP, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.estop && o.source == ARB_SRC_NEUTRAL, "ESTOP stays in effect as long as it is still the last packet");
}

static void test_human_override(void)
{
	ArbState st;
	arbiter_init(&st);
	ArbConfig c = cfg(0);
	ArbOutput o;
	rpb_pad_t cmd = P(0, 10000, 0, 0, 0, 0, 100);
	rpb_pad_t small = P(0, 3000, -2000, 100, 0, 10, 20);
	rpb_pad_t big = P(0, 20000, 0, 0, 0, 0, 0);
	uint64_t t = 10000 * MS;

	/* controller present but idle (below thresholds) and command fresh -> autopilot (small human values are ignored) */
	ArbInput in = input(t, true, small, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && pad_equal(&o.pad, &cmd) && !o.human_active, "human below thresholds -> autopilot");

	/* human moves a stick -> yield immediately, output the raw human values */
	in = input(t, true, big, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && pad_equal(&o.pad, &big) && o.human_active, "human takeover");

	/* hold for 500 ms after release (counted from the last activity time) */
	uint64_t last_active = t;
	in = input(last_active + 500 * MS, true, small, true, RPB_CMD_AUTOPILOT, cmd, last_active + 500 * MS);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && pad_equal(&o.pad, &small), "still human within 500 ms after release (output human)");
	in.now_ns = last_active + 500 * MS + 1;
	in.cmd_recv_ns = in.now_ns;
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active, "after 500 ms -> autopilot resumes");

	/* autopilot timed out, controller present -> output human (even if below thresholds) */
	in = input(t + 2000 * MS, true, small, true, RPB_CMD_AUTOPILOT, cmd, t + 1000 * MS);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && pad_equal(&o.pad, &small) && o.watchdog, "command timeout + controller present -> human");

	/* controller unplugged during the hold: human_active requires "controller present" -> autopilot resumes */
	arbiter_init(&st);
	in = input(t, true, big, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	in = input(t + 100 * MS, false, Z, true, RPB_CMD_AUTOPILOT, cmd, t + 100 * MS);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active, "controller unplugged -> no longer a human takeover");
}

static void test_gas_merge_and_deadzone(void)
{
	ArbState st;
	arbiter_init(&st);
	ArbConfig c = cfg(0);
	c.merge_gas = true;
	c.human_deadzone = 2600;
	ArbOutput o;
	rpb_pad_t cmd = P(0, 6000, 0, 0, 0, 90, 40); /* autopilot: steering 6000, braking with l2 90 */
	uint64_t t = 20000 * MS;

	/* throttle only (sticks have only drift) -> not a takeover: steering follows autopilot, r2 takes the larger value, l2 is released */
	rpb_pad_t gas = P(0, 1500, -900, 0, 0, 0, 200);
	ArbInput in = input(t, true, gas, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active && o.gas_override, "throttle only -> autopilot + throttle merge");
	CHECK(o.pad.lx == 6000 && o.pad.r2 == 200 && o.pad.l2 == 0, "steering from autopilot, r2 200, l2 0 (lx=%d r2=%d l2=%d)",
		o.pad.lx, o.pad.r2, o.pad.l2);

	rpb_pad_t cmd2 = P(0, 0, 0, 0, 0, 0, 220);
	in = input(t, true, gas, true, RPB_CMD_AUTOPILOT, cmd2, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.pad.r2 == 220 && o.gas_override, "r2 takes the larger of the two (got %d)", o.pad.r2);

	/* throttle + steering -> human takeover */
	rpb_pad_t steer = P(0, 20000, 0, 0, 0, 0, 200);
	in = input(t, true, steer, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && !o.gas_override, "throttle + steering -> human takeover");

	/* throttle merge disabled: throttle alone also counts as a takeover (old behavior) */
	arbiter_init(&st);
	ArbConfig c0 = cfg(0);
	in = input(t, true, gas, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c0, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && !o.gas_override, "--no-merge-gas: throttle = takeover");

	/* no autopilot: human drives as usual (throttle passed through), stick drift is absorbed by the deadzone */
	arbiter_init(&st);
	in = input(t, true, gas, false, 0, Z, 0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.pad.r2 == 200 && !o.gas_override, "no autopilot -> human drives");
	CHECK(o.pad.lx == 0 && o.pad.ly == 0, "drift absorbed by the deadzone (lx=%d ly=%d)", o.pad.lx, o.pad.ly);

	/* rescaling outside the deadzone: direction unchanged, full travel stays full travel */
	rpb_pad_t p = P(0, 32767, 0, -16000, 0, 0, 0);
	arbiter_deadzone(&p, 2600);
	CHECK(p.lx == 32767 && p.ly == 0, "full travel unchanged (lx=%d)", p.lx);
	CHECK(p.rx < -14000 && p.rx > -16000, "half travel slightly reduced (rx=%d)", p.rx);
	rpb_pad_t q = P(0, 2700, 0, 0, 0, 0, 0);
	arbiter_deadzone(&q, 2600);
	CHECK(q.lx > 0 && q.lx < 300, "just past the deadzone -> very small (lx=%d)", q.lx);
	rpb_pad_t dg = P(0, 30000, 30000, 0, 0, 0, 0);
	arbiter_deadzone(&dg, 2600);
	CHECK(dg.lx > 29000 && dg.lx <= 32767 && dg.ly == dg.lx, "diagonal (lx=%d ly=%d)", dg.lx, dg.ly);
	rpb_pad_t z0 = P(0, 1500, -900, 0, 0, 0, 0);
	arbiter_deadzone(&z0, 0);
	CHECK(z0.lx == 1500 && z0.ly == -900, "deadzone 0 = not applied");
}

static void test_registration(void)
{
	const char *tmpdir = getenv("TMPDIR");
	char path[1024];
	snprintf(path, sizeof(path), "%s/rpbridge-unit-XXXXXX", tmpdir && *tmpdir ? tmpdir : "/tmp");
	int fd = mkstemp(path);
	CHECK(fd >= 0, "mkstemp");
	close(fd);
	unlink(path);

	Registration r;
	memset(&r, 0, sizeof(r));
	snprintf(r.host, sizeof(r.host), "192.0.2.10");
	snprintf(r.host_id, sizeof(r.host_id), "0123456789AB");
	snprintf(r.nickname, sizeof(r.nickname), "PS5-123");
	r.ps5 = true;
	r.target = CHIAKI_TARGET_PS5_1;
	memcpy(r.regist_key, "1a2b3c4d", 8);
	for(int i = 0; i < 16; i++)
		r.rp_key[i] = (uint8_t)(0xF0 ^ i);
	r.rp_key_type = 2;
	uint8_t mac[6] = { 0x84, 0xE6, 0x57, 0xD2, 0x57, 0x73 };
	memcpy(r.server_mac, mac, 6);
	r.has_server_mac = true;
	snprintf(r.psn_account_id, sizeof(r.psn_account_id), "AbCdEfGhIjk=");
	snprintf(r.login_pin, sizeof(r.login_pin), "1234");
	snprintf(r.source, sizeof(r.source), "unit test");
	CHECK(registration_save(path, &r), "save");

	struct stat st;
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "mode 0600 (got %o)", (unsigned)(st.st_mode & 0777));

	Registration l;
	CHECK(registration_load(path, &l), "load");
	CHECK(!strcmp(l.host, r.host) && !strcmp(l.host_id, r.host_id) && !strcmp(l.nickname, r.nickname), "string fields");
	CHECK(l.ps5 && l.target == CHIAKI_TARGET_PS5_1 && l.rp_key_type == 2, "target");
	CHECK(!memcmp(l.regist_key, r.regist_key, 16) && !memcmp(l.rp_key, r.rp_key, 16), "regist key / rp key");
	CHECK(l.has_server_mac && !memcmp(l.server_mac, mac, 6), "server_mac");
	CHECK(!strcmp(l.psn_account_id, r.psn_account_id) && !strcmp(l.login_pin, "1234"), "psn / login pin");
	uint64_t cred = 0;
	CHECK(registration_wake_credential(&l, &cred) && cred == 0x1a2b3c4dull, "wake credential = 0x1a2b3c4d (got %llx)", (unsigned long long)cred);
	unlink(path);
}

/* Content fingerprint: true duplicates, slow drift (PS5 menu fade in/out / low-speed driving), large changes */
static void test_content_fp(void)
{
	enum { W = 192, H = 108 };
	static uint8_t img[W * H];
	ContentFp c;
	memset(&c, 0, sizeof(c));
	uint64_t ts = 0;
	memset(img, 100, sizeof(img));
	CHECK(!content_fp_update(&c, img, W, H, 100, &ts) && ts == 100, "first frame is new content (t_source=%llu)", (unsigned long long)ts);
	CHECK(content_fp_update(&c, img, W, H, 117, &ts) && ts == 100, "same frame again = duplicate, keeps 100 (got %llu)", (unsigned long long)ts);
	/* Slow drift: each frame makes the top 1/4 of rows 1 brighter -> mean difference vs. the previous frame is about 0.24 (always below 0.6);
	 * vs. the reference it accumulates: 0.24 -> 0.48 -> 0.72, so the 3rd frame counts as new content */
	bool is_dup[6];
	uint64_t src[6];
	for(int k = 1; k <= 6; k++)
	{
		for(int yy = 0; yy < H / 4; yy++)
			memset(img + yy * W, 100 + k, W);
		is_dup[k - 1] = content_fp_update(&c, img, W, H, 100 + 100 * (uint64_t)k, &src[k - 1]);
	}
	CHECK(is_dup[0] && is_dup[1] && src[1] == 100, "first two drift frames still count as duplicates");
	CHECK(!is_dup[2] && src[2] == 400, "accumulated change exceeds the threshold -> new content, t_source = this frame's time (got %llu)", (unsigned long long)src[2]);
	CHECK(is_dup[3] && is_dup[4] && src[4] == 400, "afterwards compares against the new reference");
	CHECK(!is_dup[5] && src[5] == 700, "accumulation exceeds the threshold a second time (got %llu)", (unsigned long long)src[5]);
	memset(img, 200, sizeof(img));
	CHECK(!content_fp_update(&c, img, W, H, 800, &ts) && ts == 800, "large whole-frame change = new content");
	CHECK(c.dup_total == 5, "duplicate count = 5 (got %llu)", (unsigned long long)c.dup_total);
}

/* Keep-awake: after idle_ns of fully neutral input, wiggle once (+amp -> -amp -> neutral); any real input resets the timer and cancels the wiggle */
static void test_keepalive(void)
{
	KeepaliveConfig cfg = { .idle_ns = 180 * 1000 * MS, .pulse_ns = 150 * MS, .amp = 9830 };
	KeepaliveState s;
	keepalive_init(&s, 0);
	rpb_pad_t p = Z;
	bool st = false;
	CHECK(!keepalive_step(&s, &cfg, 179 * 1000 * MS, &p, &st) && p.lx == 0, "no wiggle before 180 s");
	p = Z;
	CHECK(keepalive_step(&s, &cfg, 180 * 1000 * MS, &p, &st) && st && p.lx == 9830, "at 180 s -> wiggle right (lx=%d)", p.lx);
	p = Z;
	CHECK(keepalive_step(&s, &cfg, 180 * 1000 * MS + 200 * MS, &p, &st) && !st && p.lx == -9830, "then wiggle left (lx=%d)", p.lx);
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 180 * 1000 * MS + 310 * MS, &p, &st) && p.lx == 0, "back to neutral after the wiggle");
	CHECK(s.count == 1, "count = 1");
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 300 * 1000 * MS, &p, &st), "timer restarts after the wiggle: no new wiggle yet 120 s later");
	/* real input resets the timer */
	rpb_pad_t act = P(0, 0, 0, 0, 0, 0, 80);
	CHECK(!keepalive_step(&s, &cfg, 400 * 1000 * MS, &act, &st) && act.r2 == 80, "real input passes through unchanged");
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 500 * 1000 * MS, &p, &st), "no wiggle 100 s after input");
	/* real input during a wiggle -> cancel immediately */
	p = Z;
	CHECK(keepalive_step(&s, &cfg, 580 * 1000 * MS, &p, &st) && st, "wiggle again 180 s after input");
	act = P(0, 20000, 0, 0, 0, 0, 0);
	CHECK(!keepalive_step(&s, &cfg, 580 * 1000 * MS + 50 * MS, &act, &st) && act.lx == 20000, "stick pushed during the wiggle -> cancel, output unchanged");
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 580 * 1000 * MS + 100 * MS, &p, &st) && p.lx == 0, "back to timing after cancel");
	/* disabled */
	KeepaliveConfig off = cfg;
	off.idle_ns = 0;
	keepalive_init(&s, 0);
	p = Z;
	CHECK(!keepalive_step(&s, &off, 10000 * 1000 * MS, &p, &st), "idle_ns = 0 -> disabled");
}

/* Intercepted buttons (Create = 0x2000, used for gestures): not passed to the console and not a human takeover; other buttons work as usual */
static void test_intercept_buttons(void)
{
	ArbState st;
	arbiter_init(&st);
	ArbConfig c = cfg(0);
	c.intercept_buttons = 0x2000;
	ArbOutput o;
	rpb_pad_t cmd = P(0, 10000, 0, 0, 0, 0, 100);
	uint64_t t = 20000 * MS;

	ArbInput in = input(t, true, P(0x2000, 0, 0, 0, 0, 0, 0), true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active && (o.pad.buttons & 0x2000) == 0,
	      "Create only (intercepted) -> autopilot continues, not passed to the console");

	arbiter_init(&st);
	in = input(t, true, P(0x2000, 0, 0, 0, 0, 0, 0), false, 0, Z, 0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.pad.buttons == 0, "no autopilot: human output has no Create either (buttons=0x%x)", o.pad.buttons);

	arbiter_init(&st);
	in = input(t, true, P(0x2000 | 0x0001, 0, 0, 0, 0, 0, 0), true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && o.pad.buttons == 0x0001, "Create + Cross: Cross takes over and is passed through as usual, Create is not passed");
}

int main(void)
{
	rp_log_set_verbosity(-1); /* show only errors during tests */
	test_thresholds();
	test_autopilot_and_watchdog();
	test_estop();
	test_human_override();
	test_intercept_buttons();
	test_gas_merge_and_deadzone();
	test_registration();
	test_content_fp();
	test_keepalive();
	printf("unit tests: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
