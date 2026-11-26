// Content fingerprint: decides whether a just-decoded picture is "duplicate content", and gives the time the content first appeared (t_source_ns).
// Purpose: when a 30 fps game is streamed at 60 fps, every game frame is encoded twice; optical-flow speed estimation must use the time the content actually updated,
// not the decode time. Pure function, no dependency on FFmpeg/chiaki; unit tests call it directly.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CONTENT_FP_W 96
#define CONTENT_FP_H 54
#define CONTENT_FP_DUP_MEAN_X10 6 /* fingerprint mean absolute difference < 0.6 -> duplicate */

typedef struct {
	uint8_t ref[CONTENT_FP_W * CONTENT_FP_H]; /* fingerprint of the FIRST frame of the current content run (reference) */
	bool valid;
	uint64_t content_t_ns; /* time the current content first appeared */
	uint64_t dup_total;
} ContentFp;

/* Sparsely samples the Y plane (tightly packed, stride = w) and compares its mean absolute difference against the reference fingerprint:
 *   below threshold -> duplicate content: returns true,  *t_source = time of the reference content; reference not updated
 *   otherwise       -> new content:       returns false, *t_source = t_cap; reference replaced by this frame
 * The comparison is against the reference (not the previous frame), so pictures that change only slightly per frame (PS5 menu fades, slow driving)
 * accumulate until they exceed the threshold and count as new content, instead of the whole run being treated as duplicates. */
bool content_fp_update(ContentFp *c, const uint8_t *y, int w, int h, uint64_t t_cap, uint64_t *t_source);
