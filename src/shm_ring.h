// Shared-memory frame ring writer (seqlock); format defined in include/rpb_protocol.h.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	char name[64];        /* includes the leading slash, e.g. "/rpb_frames" */
	uint8_t *base;
	size_t size;
	uint32_t slot_count;
	uint32_t slot_stride;
	uint32_t max_w, max_h;
	uint64_t seq;         /* sequence number of the last fully written frame (modified only by the writer thread) */
	uint8_t *cur_slot;    /* slot obtained by shm_ring_begin() and not yet committed */
	uint64_t cur_n;
} ShmRing;

/* The name may be given with or without the leading slash ("rpb_frames" and "/rpb_frames" are equivalent). */
bool shm_ring_normalize_name(const char *in, char *out, size_t out_size);

/* Create (unlinking any old one first) and initialize the header. source is e.g. "remoteplay", "selftest". */
bool shm_ring_create(ShmRing *r, const char *name, uint32_t max_w, uint32_t max_h, uint32_t slots, const char *source);

/* Begin writing the next frame: set that slot's seq to 0 (write in progress); returns the image data pointer and capacity. */
uint8_t *shm_ring_begin(ShmRing *r, size_t *capacity);

/* Finish: fill slot header -> release -> slot.seq = n -> header.latest_seq = n -> heartbeat. */
void shm_ring_commit(ShmRing *r, uint32_t width, uint32_t height, uint32_t format, uint32_t stride_y,
		uint32_t stride_uv, uint32_t data_size, uint64_t t_capture_ns, uint64_t t_source_ns,
		uint32_t frame_index, uint32_t flags);

/* Abandon the slot from begin() (latest_seq is unchanged; readers only read the latest sequence number, so this is safe). */
void shm_ring_abort(ShmRing *r);

/* Update writer_heartbeat_ns (may be called from any thread). */
void shm_ring_heartbeat(ShmRing *r);

/* Clear the alive flag and unmap; with unlink = true also remove the name (same as Python FrameRingWriter.close()). */
void shm_ring_close(ShmRing *r, bool unlink);
