// Content fingerprint (duplicate-frame detection); see content_fp.h for details.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "content_fp.h"

#include <stddef.h>
#include <string.h>

bool content_fp_update(ContentFp *c, const uint8_t *y, int w, int h, uint64_t t_cap, uint64_t *t_source)
{
	uint8_t fp[CONTENT_FP_W * CONTENT_FP_H];
	uint32_t sad = 0;
	for(int j = 0; j < CONTENT_FP_H; j++)
	{
		const uint8_t *row = y + (size_t)((2 * j + 1) * h / (2 * CONTENT_FP_H)) * (size_t)w;
		for(int i = 0; i < CONTENT_FP_W; i++)
		{
			uint8_t px = row[(2 * i + 1) * w / (2 * CONTENT_FP_W)];
			int k = j * CONTENT_FP_W + i;
			int d = (int)px - (int)c->ref[k];
			sad += (uint32_t)(d < 0 ? -d : d);
			fp[k] = px;
		}
	}
	if(c->valid && sad < (uint32_t)(CONTENT_FP_W * CONTENT_FP_H) * CONTENT_FP_DUP_MEAN_X10 / 10)
	{
		c->dup_total++;
		*t_source = c->content_t_ns;
		return true;
	}
	memcpy(c->ref, fp, sizeof(fp));
	c->valid = true;
	c->content_t_ns = t_cap;
	*t_source = t_cap;
	return false;
}
