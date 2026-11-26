// Keep-awake; see keepalive.h for details.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "keepalive.h"

#include <string.h>

static bool pad_is_neutral(const rpb_pad_t *p)
{
	return p->buttons == 0 && p->lx == 0 && p->ly == 0 && p->rx == 0 && p->ry == 0 && p->l2 == 0 && p->r2 == 0;
}

void keepalive_init(KeepaliveState *s, uint64_t now)
{
	memset(s, 0, sizeof(*s));
	s->last_activity_ns = now;
}

bool keepalive_step(KeepaliveState *s, const KeepaliveConfig *cfg, uint64_t now, rpb_pad_t *pad, bool *started)
{
	if(started)
		*started = false;
	if(!pad_is_neutral(pad))
	{
		/* real input: reset the timer, cancel the wiggle */
		s->last_activity_ns = now;
		s->pulse_t0 = 0;
		return false;
	}
	if(cfg->idle_ns == 0)
		return false;
	if(s->pulse_t0 == 0)
	{
		if(now - s->last_activity_ns < cfg->idle_ns)
			return false;
		s->pulse_t0 = now;
		s->count++;
		if(started)
			*started = true;
	}
	uint64_t el = now - s->pulse_t0;
	if(el < cfg->pulse_ns)
		pad->lx = cfg->amp;
	else if(el < 2 * cfg->pulse_ns)
		pad->lx = (int16_t)-cfg->amp;
	else
	{
		/* wiggle done: back to neutral, restart the timer */
		s->pulse_t0 = 0;
		s->last_activity_ns = now;
		return false;
	}
	return true;
}
