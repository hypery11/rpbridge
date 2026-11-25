// 共享記憶體影格環 writer（seqlock），格式見 include/rpb_protocol.h。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	char name[64];        /* 含開頭斜線，例如 "/rpb_frames" */
	uint8_t *base;
	size_t size;
	uint32_t slot_count;
	uint32_t slot_stride;
	uint32_t max_w, max_h;
	uint64_t seq;         /* 最後一張寫完的影格序號（只有 writer 執行緒改） */
	uint8_t *cur_slot;    /* shm_ring_begin() 取得、尚未 commit 的槽 */
	uint64_t cur_n;
} ShmRing;

/* 名稱可帶或不帶開頭斜線（"rpb_frames" 與 "/rpb_frames" 相同）。 */
bool shm_ring_normalize_name(const char *in, char *out, size_t out_size);

/* 建立（先 unlink 舊的）並初始化標頭。source 例如 "remoteplay"、"selftest"。 */
bool shm_ring_create(ShmRing *r, const char *name, uint32_t max_w, uint32_t max_h, uint32_t slots, const char *source);

/* 開始寫下一張：把該槽 seq 設為 0（寫入中），回傳影像資料區指標與容量。 */
uint8_t *shm_ring_begin(ShmRing *r, size_t *capacity);

/* 完成：填槽標頭 → release → slot.seq = n → header.latest_seq = n → heartbeat。 */
void shm_ring_commit(ShmRing *r, uint32_t width, uint32_t height, uint32_t format, uint32_t stride_y,
		uint32_t stride_uv, uint32_t data_size, uint64_t t_capture_ns, uint64_t t_source_ns,
		uint32_t frame_index, uint32_t flags);

/* 放棄 begin() 的槽（latest_seq 不變，讀者只讀最新序號，所以安全）。 */
void shm_ring_abort(ShmRing *r);

/* 更新 writer_heartbeat_ns（任何執行緒皆可呼叫）。 */
void shm_ring_heartbeat(ShmRing *r);

/* 清除存活旗標、unmap；unlink = true 時一併刪除名稱（與 Python FrameRingWriter.close() 一致）。 */
void shm_ring_close(ShmRing *r, bool unlink);
