// Arbitration implementation (pure logic, no I/O).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "arbiter.h"

#include <math.h>
#include <string.h>

static inline int32_t iabs32(int32_t v) { return v < 0 ? -v : v; }

void arbiter_init(ArbState *st)
{
	memset(st, 0, sizeof(*st));
}

bool arbiter_pad_active(const rpb_pad_t *p)
{
	/* take the absolute value as int32 to avoid overflow on -32768 */
	return iabs32(p->lx) > ARB_STICK_X_THRESHOLD
		|| iabs32(p->ly) > ARB_STICK_Y_THRESHOLD
		|| iabs32(p->rx) > ARB_STICK_X_THRESHOLD
		|| iabs32(p->ry) > ARB_STICK_X_THRESHOLD
		|| p->l2 > ARB_TRIGGER_THRESHOLD
		|| p->r2 > ARB_TRIGGER_THRESHOLD
		|| p->buttons != 0;
}

static void stick_deadzone(int16_t *x, int16_t *y, int32_t dz)
{
	double fx = *x, fy = *y;
	double m = sqrt(fx * fx + fy * fy);
	if(m <= (double)dz)
	{
		*x = 0;
		*y = 0;
		return;
	}
	/* rescale outside the deadzone: deadzone edge = 0, full travel is still full travel (direction unchanged) */
	double k = ((m - dz) / (32767.0 - dz)) * 32767.0 / m;
	double nx = fx * k, ny = fy * k;
	*x = (int16_t)(nx > 32767.0 ? 32767 : nx < -32768.0 ? -32768 : lround(nx));
	*y = (int16_t)(ny > 32767.0 ? 32767 : ny < -32768.0 ? -32768 : lround(ny));
}

void arbiter_deadzone(rpb_pad_t *p, int32_t dz)
{
	if(dz <= 0)
		return;
	/* rpb_pad_t is packed: do not take member addresses directly (may be unaligned) */
	int16_t x = p->lx, y = p->ly;
	stick_deadzone(&x, &y, dz);
	p->lx = x;
	p->ly = y;
	x = p->rx;
	y = p->ry;
	stick_deadzone(&x, &y, dz);
	p->rx = x;
	p->ry = y;
}

/* throttle only: R2 above threshold, everything else (sticks, L2, buttons) within thresholds */
static bool gas_only(const rpb_pad_t *p)
{
	rpb_pad_t q = *p;
	q.r2 = 0;
	return p->r2 > ARB_TRIGGER_THRESHOLD && !arbiter_pad_active(&q);
}

bool pad_equal(const rpb_pad_t *a, const rpb_pad_t *b)
{
	return a->buttons == b->buttons && a->lx == b->lx && a->ly == b->ly && a->rx == b->rx
		&& a->ry == b->ry && a->l2 == b->l2 && a->r2 == b->r2;
}

const char *arb_source_name(ArbSource s)
{
	switch(s)
	{
		case ARB_SRC_HUMAN: return "HUMAN";
		case ARB_SRC_AUTOPILOT: return "AUTOPILOT";
		default: return "NEUTRAL";
	}
}

void arbiter_step(ArbState *st, const ArbConfig *cfg, const ArbInput *in, ArbOutput *out)
{
	memset(out, 0, sizeof(*out));

	/* intercepted buttons (used for gestures) are not forwarded to the console and do not count as human activity */
	rpb_pad_t human = in->human;
	human.buttons &= ~cfg->intercept_buttons;

	/* throttle merge: human pressing only the throttle -> not an override (merged onto the autopilot command when the autopilot is valid) */
	bool gas = cfg->merge_gas && in->gamepad_present && gas_only(&human);

	/* human_active: gamepad present and above threshold, held for hold_ns after the last activity */
	bool active_now = in->gamepad_present && arbiter_pad_active(&human) && !gas;
	if(active_now)
	{
		st->human_seen = true;
		st->human_last_active_ns = in->now_ns;
	}
	bool human_active = in->gamepad_present
		&& (active_now || (st->human_seen && in->now_ns - st->human_last_active_ns <= cfg->hold_ns));

	uint64_t age_ns = in->have_cmd && in->now_ns >= in->cmd_recv_ns ? in->now_ns - in->cmd_recv_ns : 0;
	bool ap_flag = in->have_cmd && (in->cmd_flags & RPB_CMD_AUTOPILOT);
	bool ap_fresh = ap_flag && age_ns <= cfg->watchdog_ns;
	bool estop = in->have_cmd && (in->cmd_flags & RPB_CMD_ESTOP);

	out->human_active = human_active;
	out->ap_fresh = ap_fresh;
	out->watchdog = ap_flag && !ap_fresh;
	out->estop = estop;

	if(!estop && ap_fresh && !human_active)
	{
		out->pad = in->cmd_pad;
		out->pad.buttons &= cfg->allow_buttons;
		out->pad.reserved = 0;
		out->source = ARB_SRC_AUTOPILOT;
		if(gas)
		{
			if(human.r2 > out->pad.r2)
				out->pad.r2 = human.r2;
			out->pad.l2 = 0; /* human wants to accelerate: release the autopilot's brake (also avoids pressing R2+L2 at the same time) */
			out->gas_override = true;
		}
	}
	else if(in->gamepad_present)
	{
		out->pad = human;
		arbiter_deadzone(&out->pad, cfg->human_deadzone);
		out->pad.reserved = 0;
		out->source = ARB_SRC_HUMAN;
	}
	else
	{
		memset(&out->pad, 0, sizeof(out->pad));
		out->source = ARB_SRC_NEUTRAL;
	}
}
