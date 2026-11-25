// 影像：libchiaki 的 FFmpeg 解碼 helper（VideoToolbox 硬體解碼）→ 緊密排列 NV12 → 共享記憶體影格環。
// 解碼與寫入都在 libchiaki 的影像接收執行緒上同步完成（少一次佇列、延遲最低）。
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
	struct AVFrame *sw_frame;     /* av_hwframe_transfer_data 備援用 */
	uint64_t sample_t_ns;         /* 目前這個壓縮樣本進入解碼器的時間 */
	uint32_t frame_index;
	uint64_t frames_total;
	uint64_t samples_total;
	uint64_t lost_total;
	uint64_t win_t0;              /* 1 秒視窗 fps */
	uint32_t win_frames;
	uint64_t log_t0;              /* 5 秒日誌視窗 */
	uint32_t log_frames;
	uint64_t log_lost;
	double log_dec_sum, log_dec_max, log_copy_sum, log_copy_max;
	bool warned_fmt, warned_size, logged_first;
	/* 重複影格偵測（30 fps 遊戲以 60 fps 串流時，每張遊戲畫面會出現兩次）：見 content_fp.h */
	ContentFp content;
} Video;

bool video_init(Video *v, ChiakiLog *log, ChiakiCodec codec, unsigned max_fps, ShmRing *ring, VideoStats *stats);
void video_fini(Video *v);

/* 設給 chiaki_session_set_video_sample_cb()，user = Video* */
bool video_sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user);

/* 把一張已解碼的 AVFrame（VideoToolbox / NV12 / YUV420P / P010）轉成緊密排列 NV12。selftest 不用。 */
bool video_frame_to_nv12(Video *v, struct AVFrame *frame, uint8_t *dst_y, uint8_t *dst_uv, int w, int h);
