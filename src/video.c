// Video decoding and writing to shared memory.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "video.h"

#include "log.h"
#include "util.h"

#include <CoreVideo/CoreVideo.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>

#include <string.h>

static void frame_available_cb(ChiakiFfmpegDecoder *dec, void *user);

bool video_init(Video *v, ChiakiLog *log, ChiakiCodec codec, unsigned max_fps, ShmRing *ring, VideoStats *stats)
{
	memset(v, 0, sizeof(*v));
	v->ring = ring;
	v->stats = stats;
	v->sw_frame = av_frame_alloc();
	if(!v->sw_frame)
		return false;
	if(chiaki_ffmpeg_decoder_init(&v->dec, log, codec, max_fps, "videotoolbox", NULL, frame_available_cb, v) == CHIAKI_ERR_SUCCESS)
	{
		v->hw = true;
	}
	else
	{
		LOGW("video", "VideoToolbox hardware decoder failed to start; using software decoding (much higher CPU use)");
		if(chiaki_ffmpeg_decoder_init(&v->dec, log, codec, max_fps, NULL, NULL, frame_available_cb, v) != CHIAKI_ERR_SUCCESS)
		{
			LOGE("video", "FFmpeg decoder failed to start (%s)", chiaki_codec_name(codec));
			av_frame_free(&v->sw_frame);
			return false;
		}
	}
	v->inited = true;
	v->log_t0 = v->win_t0 = mono_ns();
	LOGI("video", "Decoder: %s %s -> NV12 -> %s", chiaki_codec_name(codec), v->hw ? "VideoToolbox (hardware)" : "software", ring ? ring->name : "-");
	return true;
}

void video_fini(Video *v)
{
	if(v->inited)
		chiaki_ffmpeg_decoder_fini(&v->dec);
	v->inited = false;
	if(v->sw_frame)
		av_frame_free(&v->sw_frame);
}

bool video_sample_cb(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user)
{
	Video *v = user;
	v->samples_total++;
	if(frames_lost > 0)
	{
		v->lost_total += (uint64_t)frames_lost;
		v->log_lost += (uint64_t)frames_lost;
	}
	v->sample_t_ns = mono_ns();
	/* Feed the decoder; frame_available_cb is invoked within this call (same thread) */
	return chiaki_ffmpeg_decoder_video_sample_cb(buf, buf_size, frames_lost, frame_recovered, &v->dec);
}

/* ---------------- Pixel format conversion -> tightly packed NV12 ---------------- */

static void copy_plane(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride, size_t row_bytes, int rows)
{
	if(src_stride == row_bytes && dst_stride == row_bytes)
	{
		memcpy(dst, src, row_bytes * (size_t)rows);
		return;
	}
	for(int r = 0; r < rows; r++)
		memcpy(dst + (size_t)r * dst_stride, src + (size_t)r * src_stride, row_bytes);
}

/* 16-bit samples (P010: significant bits in the top 10 bits) -> 8-bit: take the high byte */
static void copy_plane_16_to_8(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride, int samples, int rows, int shift)
{
	for(int r = 0; r < rows; r++)
	{
		const uint16_t *s = (const uint16_t *)(const void *)(src + (size_t)r * src_stride);
		uint8_t *d = dst + (size_t)r * dst_stride;
		for(int i = 0; i < samples; i++)
			d[i] = (uint8_t)(s[i] >> shift);
	}
}

static bool copy_cvpixelbuffer(CVPixelBufferRef pb, uint8_t *dst_y, uint8_t *dst_uv, int w, int h, OSType *fmt_out)
{
	if(!pb)
		return false;
	OSType fmt = CVPixelBufferGetPixelFormatType(pb);
	*fmt_out = fmt;
	bool p8 = fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
	bool p10 = fmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
	if(!p8 && !p10)
		return false;
	if(!CVPixelBufferIsPlanar(pb) || CVPixelBufferGetPlaneCount(pb) < 2)
		return false;
	if(CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
		return false;
	bool ok = false;
	size_t pw = CVPixelBufferGetWidthOfPlane(pb, 0), ph = CVPixelBufferGetHeightOfPlane(pb, 0);
	const uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
	const uint8_t *uv = CVPixelBufferGetBaseAddressOfPlane(pb, 1);
	size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0), uvs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
	if(y && uv && pw >= (size_t)w && ph >= (size_t)h)
	{
		if(p8)
		{
			copy_plane(dst_y, (size_t)w, y, ys, (size_t)w, h);
			copy_plane(dst_uv, (size_t)w, uv, uvs, (size_t)w, h / 2);
		}
		else
		{
			copy_plane_16_to_8(dst_y, (size_t)w, y, ys, w, h, 8);
			copy_plane_16_to_8(dst_uv, (size_t)w, uv, uvs, w, h / 2, 8);
		}
		ok = true;
	}
	CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
	return ok;
}

static bool copy_sw_frame(const AVFrame *f, uint8_t *dst_y, uint8_t *dst_uv, int w, int h)
{
	switch(f->format)
	{
		case AV_PIX_FMT_NV12:
			copy_plane(dst_y, (size_t)w, f->data[0], (size_t)f->linesize[0], (size_t)w, h);
			copy_plane(dst_uv, (size_t)w, f->data[1], (size_t)f->linesize[1], (size_t)w, h / 2);
			return true;
		case AV_PIX_FMT_YUV420P:
		case AV_PIX_FMT_YUVJ420P:
			copy_plane(dst_y, (size_t)w, f->data[0], (size_t)f->linesize[0], (size_t)w, h);
			for(int r = 0; r < h / 2; r++)
			{
				const uint8_t *u = f->data[1] + (size_t)r * (size_t)f->linesize[1];
				const uint8_t *vv = f->data[2] + (size_t)r * (size_t)f->linesize[2];
				uint8_t *d = dst_uv + (size_t)r * (size_t)w;
				for(int c = 0; c < w / 2; c++)
				{
					d[2 * c] = u[c];
					d[2 * c + 1] = vv[c];
				}
			}
			return true;
		case AV_PIX_FMT_P010LE:
			copy_plane_16_to_8(dst_y, (size_t)w, f->data[0], (size_t)f->linesize[0], w, h, 8);
			copy_plane_16_to_8(dst_uv, (size_t)w, f->data[1], (size_t)f->linesize[1], w, h / 2, 8);
			return true;
		case AV_PIX_FMT_YUV420P10LE:
			copy_plane_16_to_8(dst_y, (size_t)w, f->data[0], (size_t)f->linesize[0], w, h, 2);
			for(int r = 0; r < h / 2; r++)
			{
				const uint16_t *u = (const uint16_t *)(const void *)(f->data[1] + (size_t)r * (size_t)f->linesize[1]);
				const uint16_t *vv = (const uint16_t *)(const void *)(f->data[2] + (size_t)r * (size_t)f->linesize[2]);
				uint8_t *d = dst_uv + (size_t)r * (size_t)w;
				for(int c = 0; c < w / 2; c++)
				{
					d[2 * c] = (uint8_t)(u[c] >> 2);
					d[2 * c + 1] = (uint8_t)(vv[c] >> 2);
				}
			}
			return true;
		default:
			return false;
	}
}

bool video_frame_to_nv12(Video *v, AVFrame *frame, uint8_t *dst_y, uint8_t *dst_uv, int w, int h)
{
	if(frame->format == AV_PIX_FMT_VIDEOTOOLBOX)
	{
		OSType fmt = 0;
		if(copy_cvpixelbuffer((CVPixelBufferRef)(void *)frame->data[3], dst_y, dst_uv, w, h, &fmt))
			return true;
		/* Unrecognized CVPixelBuffer format: let FFmpeg transfer it to system memory, then process it */
		av_frame_unref(v->sw_frame);
		if(av_hwframe_transfer_data(v->sw_frame, frame, 0) < 0)
			return false;
		bool ok = copy_sw_frame(v->sw_frame, dst_y, dst_uv, w, h);
		if(!ok && !v->warned_fmt)
		{
			v->warned_fmt = true;
			LOGW("video", "Unsupported pixel format: CVPixelBuffer '%c%c%c%c' -> %s", (char)(fmt >> 24), (char)(fmt >> 16), (char)(fmt >> 8), (char)fmt,
					av_get_pix_fmt_name((enum AVPixelFormat)v->sw_frame->format));
		}
		av_frame_unref(v->sw_frame);
		return ok;
	}
	bool ok = copy_sw_frame(frame, dst_y, dst_uv, w, h);
	if(!ok && !v->warned_fmt)
	{
		v->warned_fmt = true;
		LOGW("video", "Unsupported pixel format: %s", av_get_pix_fmt_name((enum AVPixelFormat)frame->format));
	}
	return ok;
}

static void frame_available_cb(ChiakiFfmpegDecoder *dec, void *user)
{
	Video *v = user;
	int32_t lost = 0;
	ChiakiFfmpegFrame f = chiaki_ffmpeg_decoder_pull_frame(dec, &lost);
	if(!f.frame)
		return;
	/* decode completion time = frame available time */
	uint64_t t_cap = mono_ns();
	AVFrame *frame = f.frame;
	int w = frame->width, h = frame->height;

	if(!v->ring)
	{
		av_frame_free(&f.frame);
		return;
	}
	if(w <= 0 || h <= 0 || (uint32_t)w > v->ring->max_w || (uint32_t)h > v->ring->max_h || (w & 1) || (h & 1))
	{
		if(!v->warned_size)
		{
			v->warned_size = true;
			LOGE("video", "Frame size %dx%d exceeds the shared memory limit %ux%u (or is odd); dropping it", w, h, v->ring->max_w, v->ring->max_h);
		}
		av_frame_free(&f.frame);
		return;
	}

	size_t cap = 0;
	size_t need = (size_t)w * (size_t)h * 3 / 2;
	uint8_t *dst = shm_ring_begin(v->ring, &cap);
	bool ok = need <= cap && video_frame_to_nv12(v, frame, dst, dst + (size_t)w * (size_t)h, w, h);
	if(!ok)
	{
		shm_ring_abort(v->ring);
		av_frame_free(&f.frame);
		return;
	}
	v->frame_index++;
	uint32_t slot_flags = 0;
	uint64_t t_src = t_cap;
	if(content_fp_update(&v->content, dst, w, h, t_cap, &t_src))
		slot_flags |= RPB_SLOT_FLAG_DUPLICATE;
	shm_ring_commit(v->ring, (uint32_t)w, (uint32_t)h, RPB_FMT_NV12, (uint32_t)w, (uint32_t)w, (uint32_t)need,
			t_cap, t_src, v->frame_index, slot_flags);
	uint64_t t_done = mono_ns();

	if(!v->logged_first)
	{
		v->logged_first = true;
		const char *pf = frame->format == AV_PIX_FMT_VIDEOTOOLBOX ? "videotoolbox_vld" : av_get_pix_fmt_name((enum AVPixelFormat)frame->format);
		LOGI("video", "First frame: %dx%d (%s) -> NV12 written to %s", w, h, pf ? pf : "?", v->ring->name);
	}
	av_frame_free(&f.frame);

	v->frames_total++;
	if(v->stats)
	{
		atomic_store(&v->stats->frames, (uint32_t)v->frames_total);
		atomic_store(&v->stats->last_frame_t_ns, t_cap);
		atomic_store(&v->stats->wh, ((uint32_t)w << 16) | (uint32_t)h);
	}

	double dec_ms = v->sample_t_ns && t_cap >= v->sample_t_ns ? (double)(t_cap - v->sample_t_ns) / 1e6 : 0;
	double copy_ms = (double)(t_done - t_cap) / 1e6;
	v->log_frames++;
	v->log_dec_sum += dec_ms;
	v->log_copy_sum += copy_ms;
	if(dec_ms > v->log_dec_max)
		v->log_dec_max = dec_ms;
	if(copy_ms > v->log_copy_max)
		v->log_copy_max = copy_ms;

	v->win_frames++;
	if(t_done - v->win_t0 >= NS_PER_S)
	{
		double fps = (double)v->win_frames * 1e9 / (double)(t_done - v->win_t0);
		if(v->stats)
			atomic_store(&v->stats->fps_x100, (uint32_t)(fps * 100.0 + 0.5));
		v->win_t0 = t_done;
		v->win_frames = 0;
	}
	if(t_done - v->log_t0 >= 5 * NS_PER_S)
	{
		double dt = (double)(t_done - v->log_t0) / 1e9;
		LOGI("video", "Decoded %.1f fps (%.1f s: %u frames, %dx%d, %llu lost); decode avg %.2f / max %.2f ms; NV12 copy avg %.2f / max %.2f ms",
				v->log_frames / dt, dt, v->log_frames, w, h, (unsigned long long)v->log_lost,
				v->log_dec_sum / v->log_frames, v->log_dec_max, v->log_copy_sum / v->log_frames, v->log_copy_max);
		v->log_t0 = t_done;
		v->log_frames = 0;
		v->log_lost = 0;
		v->log_dec_sum = v->log_dec_max = v->log_copy_sum = v->log_copy_max = 0;
	}
}
