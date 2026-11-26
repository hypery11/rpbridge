// Video: libchiaki FFmpeg decode helper (VideoToolbox hardware decoding) -> tightly packed NV12 -> shared-memory frame ring.
// Decoding and writing both happen synchronously on the libchiaki video receive thread (one less queue, lowest latency).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "content_fp.h"
#include "control.h"
#include "shm_ring.h"

#include <chiaki/common.h>
#include <chiaki/ffmpegdecoder.h>
#include <chiaki/log.h>

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	ChiakiFfmpegDecoder dec;
	bool inited;
	bool hw;
	ShmRing *ring;
	VideoStats *stats;
	struct AVFrame *sw_frame;     /* for the av_hwframe_transfer_data fallback */
	uint64_t sample_t_ns;         /* time the current compressed sample entered the decoder */
	uint32_t frame_index;
	uint64_t frames_total;
	uint64_t samples_total;
	uint64_t lost_total;
	uint64_t win_t0;              /* 1 s window fps */
	uint32_t win_frames;
	uint64_t log_t0;              /* 5 s log window */
	uint32_t log_frames;
	uint64_t log_lost;
	double log_dec_sum, log_dec_max, log_copy_sum, log_copy_max;
	bool warned_fmt, warned_size, logged_first;
	/* Duplicate-frame detection (when a 30 fps game is streamed at 60 fps, each game image appears twice): see content_fp.h */
	ContentFp content;
} Video;

bool video_init(Video *v, ChiakiLog *log, ChiakiCodec codec, unsigned max_fps, ShmRing *ring, VideoStats *stats);
void video_fini(Video *v);

/* Pass to chiaki_session_set_video_sample_cb(), user = Video* */
bool video_sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user);

/* Convert one decoded AVFrame (VideoToolbox / NV12 / YUV420P / P010) to tightly packed NV12. Not used by selftest. */
bool video_frame_to_nv12(Video *v, struct AVFrame *frame, uint8_t *dst_y, uint8_t *dst_uv, int w, int h);
