// rpbridge decodetest: no PS5 needed. Feeds an H.264/H.265 Annex-B elementary stream (e.g. an .h264 produced by ffmpeg)
// frame by frame into exactly the same decode path as run (libchiaki FFmpeg helper -> VideoToolbox -> NV12 -> shared memory)
// to verify hardware decoding and NV12 conversion and to measure decode latency.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "commands.h"

#include "control.h"
#include "log.h"
#include "shm_ring.h"
#include "util.h"
#include "video.h"

#include <chiaki/common.h>

#include <libavcodec/avcodec.h>

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(void)
{
	fprintf(stderr,
		"Usage: rpbridge decodetest --input FILE [--codec h264|h265] [--shm NAME] [--fps F] [--loop N] [--hold S]\n"
		"  Feed an Annex-B elementary stream frame by frame to the decoder that run uses (VideoToolbox -> NV12 -> shared memory).\n"
		"  Make a test file: ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=60 -t 5 -c:v libx264 -bf 0 -g 60 test.h264\n"
		"  --fps F    Feed rate (default 60; 0 = as fast as possible)   --loop N  Repeat N times (default 1)\n"
		"  --hold S   Keep the shared memory for S seconds at the end (so readers get the last frame; default 1)\n");
}

int cmd_decodetest(int argc, char **argv)
{
	const char *input = NULL, *shm_name = RPB_SHM_DEFAULT_NAME;
	ChiakiCodec codec = CHIAKI_CODEC_H264;
	double fps = 60.0, hold_s = 1.0;
	long loops = 1;
	enum { O_IN = 1000, O_CODEC, O_SHM, O_FPS, O_LOOP, O_HOLD };
	static const struct option opts[] = {
		{ "input", required_argument, NULL, O_IN },
		{ "codec", required_argument, NULL, O_CODEC },
		{ "shm", required_argument, NULL, O_SHM },
		{ "fps", required_argument, NULL, O_FPS },
		{ "loop", required_argument, NULL, O_LOOP },
		{ "hold", required_argument, NULL, O_HOLD },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'H' },
		{ 0 }
	};
	optind = 1;
	optreset = 1;
	int ch;
	while((ch = getopt_long(argc, argv, "v", opts, NULL)) != -1)
	{
		switch(ch)
		{
			case O_IN: input = optarg; break;
			case O_CODEC:
				if(!strcmp(optarg, "h264")) codec = CHIAKI_CODEC_H264;
				else if(!strcmp(optarg, "h265") || !strcmp(optarg, "hevc")) codec = CHIAKI_CODEC_H265;
				else { fprintf(stderr, "--codec must be h264 or h265\n"); return 2; }
				break;
			case O_SHM: shm_name = optarg; break;
			case O_FPS:
				if(!parse_double(optarg, &fps) || fps < 0 || fps > 1000) { fprintf(stderr, "Invalid --fps\n"); return 2; }
				break;
			case O_LOOP:
				if(!parse_int_range(optarg, 1, 1000, &loops)) { fprintf(stderr, "Invalid --loop\n"); return 2; }
				break;
			case O_HOLD:
				if(!parse_double(optarg, &hold_s) || hold_s < 0 || hold_s > 60) { fprintf(stderr, "Invalid --hold\n"); return 2; }
				break;
			case 'v': rp_log_set_verbosity(rp_log_verbosity() + 1); break;
			case 'H': usage(); return 0;
			default: usage(); return 2;
		}
	}
	if(!input || optind < argc)
	{
		usage();
		return 2;
	}

	FILE *f = fopen(input, "rb");
	if(!f)
	{
		LOGE("dectest", "Cannot open %s", input);
		return 1;
	}
	fseek(f, 0, SEEK_END);
	long fsize = ftell(f);
	fseek(f, 0, SEEK_SET);
	if(fsize <= 0 || fsize > 1024L * 1024 * 1024)
	{
		fclose(f);
		LOGE("dectest", "File size out of range");
		return 1;
	}
	uint8_t *data = malloc((size_t)fsize + AV_INPUT_BUFFER_PADDING_SIZE);
	if(!data || fread(data, 1, (size_t)fsize, f) != (size_t)fsize)
	{
		fclose(f);
		free(data);
		LOGE("dectest", "Cannot read the file");
		return 1;
	}
	fclose(f);
	memset(data + fsize, 0, AV_INPUT_BUFFER_PADDING_SIZE);

	install_signal_handlers();
	chiaki_lib_init();
	static ChiakiLog log;
	rp_chiaki_log_init(&log);

	static ShmRing ring;
	if(!shm_ring_create(&ring, shm_name, RPB_SHM_DEFAULT_MAX_W, RPB_SHM_DEFAULT_MAX_H, RPB_SHM_DEFAULT_SLOTS, "decodetest"))
	{
		free(data);
		return 1;
	}
	static VideoStats vstats;
	video_stats_init(&vstats);
	static Video video;
	if(!video_init(&video, &log, codec, fps > 0 ? (unsigned)fps : 60, &ring, &vstats))
	{
		shm_ring_close(&ring, true);
		free(data);
		return 1;
	}

	/* Use the FFmpeg parser to split the byte stream into "one frame per sample", the same unit the libchiaki video receiver hands out */
	enum AVCodecID cid = chiaki_codec_is_h265(codec) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
	const AVCodec *pc = avcodec_find_decoder(cid);
	AVCodecContext *pctx = avcodec_alloc_context3(pc);
	uint8_t *sample = malloc((size_t)fsize + AV_INPUT_BUFFER_PADDING_SIZE);
	int rc = 0;
	uint64_t samples = 0, rejected = 0;
	uint64_t t0 = mono_ns();
	uint64_t period = fps > 0 ? (uint64_t)(1e9 / fps) : 0, next = t0;
	for(long l = 0; l < loops && !g_stop_requested; l++)
	{
		AVCodecParserContext *parser = av_parser_init(cid);
		if(!parser || !pctx || !sample)
		{
			LOGE("dectest", "Cannot create the parser");
			rc = 1;
			break;
		}
		const uint8_t *p = data;
		int left = (int)fsize;
		bool eof = false;
		while(!g_stop_requested)
		{
			uint8_t *out = NULL;
			int out_size = 0;
			/* After all data is fed, call again with NULL/0 to flush out the last frame */
			int used = av_parser_parse2(parser, pctx, &out, &out_size, eof ? NULL : p, eof ? 0 : left,
					AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
			if(used < 0)
				break;
			if(!eof)
			{
				p += used;
				left -= used;
				if(left <= 0)
					eof = true;
			}
			if(out_size <= 0)
			{
				if(eof && used == 0)
					break;
				continue;
			}
			if(period)
			{
				sleep_until_ns(next);
				next += period;
			}
			memcpy(sample, out, (size_t)out_size);
			memset(sample + out_size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
			if(!video_sample_cb(sample, (size_t)out_size, 0, false, &video))
				rejected++;
			samples++;
		}
		av_parser_close(parser);
	}
	double dt = (double)(mono_ns() - t0) / 1e9;
	uint32_t frames = atomic_load(&vstats.frames);
	LOGI("dectest", "Done: %llu samples -> %u frames decoded (%.1f s, %.1f fps, %llu rejected)", (unsigned long long)samples, frames, dt,
			frames / (dt > 0 ? dt : 1), (unsigned long long)rejected);
	printf("samples=%llu frames=%u seconds=%.3f fps=%.2f rejected=%llu hw=%d\n", (unsigned long long)samples, frames, dt,
			frames / (dt > 0 ? dt : 1), (unsigned long long)rejected, video.hw ? 1 : 0);
	fflush(stdout);
	if(frames == 0)
		rc = 1;

	uint64_t hold_until = mono_ns() + (uint64_t)(hold_s * 1e9);
	while(!g_stop_requested && mono_ns() < hold_until)
	{
		shm_ring_heartbeat(&ring);
		sleep_ms(20);
	}

	video_fini(&video);
	shm_ring_close(&ring, true);
	avcodec_free_context(&pctx);
	free(sample);
	free(data);
	return rc;
}
