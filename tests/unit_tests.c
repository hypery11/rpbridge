// rpbridge 單元測試：仲裁規則的邊界條件（逐條對照 rpb_protocol.h）與註冊檔讀寫。
// 建置與執行：cmake --build build --target rpbridge_unit_tests && build/rpbridge_unit_tests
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
	/* 門檻是嚴格大於 */
	CHECK(!arbiter_pad_active(&Z), "neutral");
	rpb_pad_t p;
	p = P(0, 8192, 0, 0, 0, 0, 0); CHECK(!arbiter_pad_active(&p), "lx 8192 不算");
	p = P(0, 8193, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "lx 8193 算");
	p = P(0, -8193, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "lx -8193 算");
	p = P(0, -32768, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "lx -32768（abs 不溢位）");
	p = P(0, 0, 16384, 0, 0, 0, 0); CHECK(!arbiter_pad_active(&p), "ly 16384 不算");
	p = P(0, 0, -16385, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "ly -16385 算");
	p = P(0, 0, 0, 8192, 0, 0, 0); CHECK(!arbiter_pad_active(&p), "rx 8192 不算");
	p = P(0, 0, 0, 8193, 0, 0, 0); CHECK(arbiter_pad_active(&p), "rx 8193 算");
	p = P(0, 0, 0, 0, -8193, 0, 0); CHECK(arbiter_pad_active(&p), "ry -8193 算（ry 門檻是 8192）");
	p = P(0, 0, 0, 0, 8192, 0, 0); CHECK(!arbiter_pad_active(&p), "ry 8192 不算");
	p = P(0, 0, 0, 0, 0, 30, 30); CHECK(!arbiter_pad_active(&p), "l2/r2 30 不算");
	p = P(0, 0, 0, 0, 0, 31, 0); CHECK(arbiter_pad_active(&p), "l2 31 算");
	p = P(0, 0, 0, 0, 0, 0, 31); CHECK(arbiter_pad_active(&p), "r2 31 算");
	p = P(1u << 15, 0, 0, 0, 0, 0, 0); CHECK(arbiter_pad_active(&p), "任何按鈕都算");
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
	CHECK(o.source == ARB_SRC_NEUTRAL && pad_equal(&o.pad, &Z) && !o.watchdog && !o.estop && !o.human_active, "沒有指令 → 中立");

	in = input(t0, false, Z, true, RPB_CMD_AUTOPILOT, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	rpb_pad_t want = cmd;
	want.buttons = 0;
	CHECK(o.source == ARB_SRC_AUTOPILOT && pad_equal(&o.pad, &want) && o.ap_fresh, "AUTOPILOT 新鮮 → 輸出指令，按鈕遮成 0");

	ArbConfig c1 = cfg(0x1);
	arbiter_step(&st, &c1, &in, &o);
	CHECK(o.pad.buttons == 0x1, "白名單 0x1 只放行 CROSS（得到 0x%x）", o.pad.buttons);

	in.now_ns = t0 + 100 * MS; /* 年齡剛好 100 ms：仍新鮮（<=） */
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.watchdog, "年齡 100 ms 仍輸出");
	in.now_ns = t0 + 100 * MS + 1;
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_NEUTRAL && pad_equal(&o.pad, &Z) && o.watchdog, "年齡 > 100 ms → watchdog、中立");

	in = input(t0, false, Z, true, 0, cmd, t0); /* AUTOPILOT 旗標 0 */
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_NEUTRAL && !o.watchdog && !o.ap_fresh, "AUTOPILOT=0 → 中立，不算 watchdog");
	in.now_ns = t0 + 500 * MS;
	arbiter_step(&st, &c, &in, &o);
	CHECK(!o.watchdog, "AUTOPILOT=0 的指令變舊也不算 watchdog");

	ArbConfig c50 = cfg(0);
	c50.watchdog_ns = 50 * MS;
	in = input(t0 + 51 * MS, false, Z, true, RPB_CMD_AUTOPILOT, cmd, t0);
	arbiter_step(&st, &c50, &in, &o);
	CHECK(o.watchdog && o.source == ARB_SRC_NEUTRAL, "--watchdog-ms 50 生效");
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
	CHECK(o.estop && o.source == ARB_SRC_NEUTRAL && pad_equal(&o.pad, &Z), "ESTOP（無手把）→ 中立");

	rpb_pad_t human = P(0, 100, -50, 0, 0, 3, 0); /* 有手把但沒超過門檻 */
	in = input(t0, true, human, true, RPB_CMD_AUTOPILOT | RPB_CMD_ESTOP, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.estop && o.source == ARB_SRC_HUMAN && pad_equal(&o.pad, &human), "ESTOP（有手把）→ 輸出 human");

	in = input(t0 + 10 * 1000 * MS, false, Z, true, RPB_CMD_ESTOP, cmd, t0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.estop && o.source == ARB_SRC_NEUTRAL, "ESTOP 只要還是最後一包就一直有效");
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

	/* 有手把但沒動（低於門檻）且指令新鮮 → 自動駕駛（人類的小數值被忽略） */
	ArbInput in = input(t, true, small, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && pad_equal(&o.pad, &cmd) && !o.human_active, "人類低於門檻 → 自動駕駛");

	/* 人類推桿 → 立刻讓手，輸出 human 原值 */
	in = input(t, true, big, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && pad_equal(&o.pad, &big) && o.human_active, "人類接管");

	/* 放開後保持 500 ms（以最後一次活動時間起算） */
	uint64_t last_active = t;
	in = input(last_active + 500 * MS, true, small, true, RPB_CMD_AUTOPILOT, cmd, last_active + 500 * MS);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && pad_equal(&o.pad, &small), "放開後 500 ms 內仍是人類（輸出 human）");
	in.now_ns = last_active + 500 * MS + 1;
	in.cmd_recv_ns = in.now_ns;
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active, "超過 500 ms → 自動駕駛恢復");

	/* 自動駕駛逾時、有手把 → 輸出 human（即使沒超過門檻） */
	in = input(t + 2000 * MS, true, small, true, RPB_CMD_AUTOPILOT, cmd, t + 1000 * MS);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && pad_equal(&o.pad, &small) && o.watchdog, "指令逾時 + 有手把 → human");

	/* 手把在保持期間拔掉：human_active 需要「有手把」→ 自動駕駛恢復 */
	arbiter_init(&st);
	in = input(t, true, big, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	in = input(t + 100 * MS, false, Z, true, RPB_CMD_AUTOPILOT, cmd, t + 100 * MS);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active, "手把拔掉 → 不再算人類接管");
}

static void test_gas_merge_and_deadzone(void)
{
	ArbState st;
	arbiter_init(&st);
	ArbConfig c = cfg(0);
	c.merge_gas = true;
	c.human_deadzone = 2600;
	ArbOutput o;
	rpb_pad_t cmd = P(0, 6000, 0, 0, 0, 90, 40); /* 自動駕駛：方向 6000、正在煞車 l2 90 */
	uint64_t t = 20000 * MS;

	/* 只踩油門（搖桿只有漂移）→ 不算接管：方向盤照自動駕駛，r2 取較大、l2 放掉 */
	rpb_pad_t gas = P(0, 1500, -900, 0, 0, 0, 200);
	ArbInput in = input(t, true, gas, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_AUTOPILOT && !o.human_active && o.gas_override, "只踩油門 → 自動駕駛＋油門疊加");
	CHECK(o.pad.lx == 6000 && o.pad.r2 == 200 && o.pad.l2 == 0, "方向用自動駕駛的、r2 200、l2 0（lx=%d r2=%d l2=%d）",
		o.pad.lx, o.pad.r2, o.pad.l2);

	rpb_pad_t cmd2 = P(0, 0, 0, 0, 0, 0, 220);
	in = input(t, true, gas, true, RPB_CMD_AUTOPILOT, cmd2, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.pad.r2 == 220 && o.gas_override, "r2 取兩者較大（得到 %d）", o.pad.r2);

	/* 油門＋打方向 → 人類接管 */
	rpb_pad_t steer = P(0, 20000, 0, 0, 0, 0, 200);
	in = input(t, true, steer, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && !o.gas_override, "油門＋方向 → 人類接管");

	/* 關掉油門疊加：只踩油門也算接管（舊行為） */
	arbiter_init(&st);
	ArbConfig c0 = cfg(0);
	in = input(t, true, gas, true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c0, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && !o.gas_override, "--no-merge-gas：油門 = 接管");

	/* 沒有自動駕駛：人類照常開（油門照傳），搖桿漂移被死區吃掉 */
	arbiter_init(&st);
	in = input(t, true, gas, false, 0, Z, 0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.pad.r2 == 200 && !o.gas_override, "沒有自動駕駛 → 人類開");
	CHECK(o.pad.lx == 0 && o.pad.ly == 0, "漂移被死區吃掉（lx=%d ly=%d）", o.pad.lx, o.pad.ly);

	/* 死區外重新縮放：方向不變、滿行程仍是滿行程 */
	rpb_pad_t p = P(0, 32767, 0, -16000, 0, 0, 0);
	arbiter_deadzone(&p, 2600);
	CHECK(p.lx == 32767 && p.ly == 0, "滿行程不變（lx=%d）", p.lx);
	CHECK(p.rx < -14000 && p.rx > -16000, "半行程略縮（rx=%d）", p.rx);
	rpb_pad_t q = P(0, 2700, 0, 0, 0, 0, 0);
	arbiter_deadzone(&q, 2600);
	CHECK(q.lx > 0 && q.lx < 300, "剛過死區 → 很小（lx=%d）", q.lx);
	rpb_pad_t dg = P(0, 30000, 30000, 0, 0, 0, 0);
	arbiter_deadzone(&dg, 2600);
	CHECK(dg.lx > 29000 && dg.lx <= 32767 && dg.ly == dg.lx, "斜角（lx=%d ly=%d）", dg.lx, dg.ly);
	rpb_pad_t z0 = P(0, 1500, -900, 0, 0, 0, 0);
	arbiter_deadzone(&z0, 0);
	CHECK(z0.lx == 1500 && z0.ly == -900, "死區 0 = 不套");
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
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "權限 0600（得到 %o）", (unsigned)(st.st_mode & 0777));

	Registration l;
	CHECK(registration_load(path, &l), "load");
	CHECK(!strcmp(l.host, r.host) && !strcmp(l.host_id, r.host_id) && !strcmp(l.nickname, r.nickname), "字串欄位");
	CHECK(l.ps5 && l.target == CHIAKI_TARGET_PS5_1 && l.rp_key_type == 2, "target");
	CHECK(!memcmp(l.regist_key, r.regist_key, 16) && !memcmp(l.rp_key, r.rp_key, 16), "regist key / rp key");
	CHECK(l.has_server_mac && !memcmp(l.server_mac, mac, 6), "server_mac");
	CHECK(!strcmp(l.psn_account_id, r.psn_account_id) && !strcmp(l.login_pin, "1234"), "psn / login pin");
	uint64_t cred = 0;
	CHECK(registration_wake_credential(&l, &cred) && cred == 0x1a2b3c4dull, "喚醒憑證 = 0x1a2b3c4d（得到 %llx）", (unsigned long long)cred);
	unlink(path);
}

/* 內容指紋：真正的重複、緩慢漂移（PS5 選單淡入淡出／低速行車）、大變化 */
static void test_content_fp(void)
{
	enum { W = 192, H = 108 };
	static uint8_t img[W * H];
	ContentFp c;
	memset(&c, 0, sizeof(c));
	uint64_t ts = 0;
	memset(img, 100, sizeof(img));
	CHECK(!content_fp_update(&c, img, W, H, 100, &ts) && ts == 100, "第一張是新內容（t_source=%llu）", (unsigned long long)ts);
	CHECK(content_fp_update(&c, img, W, H, 117, &ts) && ts == 100, "同一張再來一次 = 重複，沿用 100（得到 %llu）", (unsigned long long)ts);
	/* 緩慢漂移：每張把上面 1/4 的列再亮 1 → 跟上一張比平均差約 0.24（永遠低於 0.6）；
	 * 跟參考比會累積：0.24 → 0.48 → 0.72，第 3 張就算新內容 */
	bool is_dup[6];
	uint64_t src[6];
	for(int k = 1; k <= 6; k++)
	{
		for(int yy = 0; yy < H / 4; yy++)
			memset(img + yy * W, 100 + k, W);
		is_dup[k - 1] = content_fp_update(&c, img, W, H, 100 + 100 * (uint64_t)k, &src[k - 1]);
	}
	CHECK(is_dup[0] && is_dup[1] && src[1] == 100, "漂移的前兩張仍算重複");
	CHECK(!is_dup[2] && src[2] == 400, "累積變化超過門檻 → 新內容，t_source = 這張的時間（得到 %llu）", (unsigned long long)src[2]);
	CHECK(is_dup[3] && is_dup[4] && src[4] == 400, "之後改跟新的參考比");
	CHECK(!is_dup[5] && src[5] == 700, "第二次累積超過門檻（得到 %llu）", (unsigned long long)src[5]);
	memset(img, 200, sizeof(img));
	CHECK(!content_fp_update(&c, img, W, H, 800, &ts) && ts == 800, "整張大變化 = 新內容");
	CHECK(c.dup_total == 5, "重複計數 = 5（得到 %llu）", (unsigned long long)c.dup_total);
}

/* 保持喚醒：完全中立 idle_ns 後擺一下（+amp → −amp → 中立），任何真實輸入都重設計時、取消擺動 */
static void test_keepalive(void)
{
	KeepaliveConfig cfg = { .idle_ns = 180 * 1000 * MS, .pulse_ns = 150 * MS, .amp = 9830 };
	KeepaliveState s;
	keepalive_init(&s, 0);
	rpb_pad_t p = Z;
	bool st = false;
	CHECK(!keepalive_step(&s, &cfg, 179 * 1000 * MS, &p, &st) && p.lx == 0, "未滿 180 s 不擺");
	p = Z;
	CHECK(keepalive_step(&s, &cfg, 180 * 1000 * MS, &p, &st) && st && p.lx == 9830, "滿 180 s → 往右擺（lx=%d）", p.lx);
	p = Z;
	CHECK(keepalive_step(&s, &cfg, 180 * 1000 * MS + 200 * MS, &p, &st) && !st && p.lx == -9830, "接著往左擺（lx=%d）", p.lx);
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 180 * 1000 * MS + 310 * MS, &p, &st) && p.lx == 0, "擺完回中立");
	CHECK(s.count == 1, "計數 = 1");
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 300 * 1000 * MS, &p, &st), "擺完重新計時：120 s 後還不會再擺");
	/* 真實輸入重設計時 */
	rpb_pad_t act = P(0, 0, 0, 0, 0, 0, 80);
	CHECK(!keepalive_step(&s, &cfg, 400 * 1000 * MS, &act, &st) && act.r2 == 80, "真實輸入原樣通過");
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 500 * 1000 * MS, &p, &st), "輸入後 100 s 不擺");
	/* 擺動中出現真實輸入 → 立刻取消 */
	p = Z;
	CHECK(keepalive_step(&s, &cfg, 580 * 1000 * MS, &p, &st) && st, "輸入後 180 s 再擺");
	act = P(0, 20000, 0, 0, 0, 0, 0);
	CHECK(!keepalive_step(&s, &cfg, 580 * 1000 * MS + 50 * MS, &act, &st) && act.lx == 20000, "擺動中有人推搖桿 → 取消、原樣輸出");
	p = Z;
	CHECK(!keepalive_step(&s, &cfg, 580 * 1000 * MS + 100 * MS, &p, &st) && p.lx == 0, "取消後回到計時");
	/* 關閉 */
	KeepaliveConfig off = cfg;
	off.idle_ns = 0;
	keepalive_init(&s, 0);
	p = Z;
	CHECK(!keepalive_step(&s, &off, 10000 * 1000 * MS, &p, &st), "idle_ns = 0 → 關閉");
}

/* 攔截的按鈕（Create = 0x2000，手勢用）：不傳給主機、不算人類接管；其他按鈕照常 */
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
	      "只按 Create（被攔截）→ 自動駕駛照常、不傳給主機");

	arbiter_init(&st);
	in = input(t, true, P(0x2000, 0, 0, 0, 0, 0, 0), false, 0, Z, 0);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.pad.buttons == 0, "沒有自動駕駛：人類輸出裡也沒有 Create（buttons=0x%x）", o.pad.buttons);

	arbiter_init(&st);
	in = input(t, true, P(0x2000 | 0x0001, 0, 0, 0, 0, 0, 0), true, RPB_CMD_AUTOPILOT, cmd, t);
	arbiter_step(&st, &c, &in, &o);
	CHECK(o.source == ARB_SRC_HUMAN && o.human_active && o.pad.buttons == 0x0001, "Create + ×：× 照常接管並傳出，Create 不傳");
}

int main(void)
{
	rp_log_set_verbosity(-1); /* 測試時只顯示錯誤 */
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
