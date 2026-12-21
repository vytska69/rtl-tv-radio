/*
 * player - plays a single-program MPEG-TS fed from memory.
 * FFmpeg demux/decode (+ bwdif deinterlace, DVB subtitles), CoreAudio output,
 * video frames delivered as BGRA CVPixelBuffers when due (audio master clock).
 * GPL-3.0-or-later
 */
#include "player.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <math.h>
#include <sys/time.h>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#ifndef WAVE_FORMAT_IEEE_FLOAT
#define WAVE_FORMAT_IEEE_FLOAT 0x0003
#endif
#define WO_BUFS 6
#define WO_FRAMES 960
#else
#include <CoreVideo/CoreVideo.h>
#include <AudioToolbox/AudioToolbox.h>
#endif
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersrc.h>
#include <libavfilter/buffersink.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#ifndef _WIN32
#include <libavutil/hwcontext_videotoolbox.h>
#endif

#define TS_RING (12 << 20)
#define AR_RATE 48000
#define AR_FRAMES (AR_RATE * 2)
#define MAX_SUBS 8

static double now_sec(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

/* ---------- packet queue ---------- */

typedef struct pnode { AVPacket *pkt; struct pnode *next; } pnode;
typedef struct {
	pnode *head, *tail;
	int n;
	pthread_mutex_t lk;
	pthread_cond_t cv;
} pktq;

static void q_init(pktq *q) { memset(q, 0, sizeof *q); pthread_mutex_init(&q->lk, NULL); pthread_cond_init(&q->cv, NULL); }

static void q_put(pktq *q, AVPacket *pkt)
{
	pnode *n = malloc(sizeof *n);
	if (!n) { av_packet_free(&pkt); return; }
	n->pkt = pkt;
	n->next = NULL;
	pthread_mutex_lock(&q->lk);
	if (q->tail) q->tail->next = n; else q->head = n;
	q->tail = n;
	q->n++;
	pthread_cond_signal(&q->cv);
	pthread_mutex_unlock(&q->lk);
}

/* NULL on abort; pkt with data==NULL means flush */
static AVPacket *q_get(pktq *q, volatile int *abort_flag)
{
	AVPacket *r = NULL;
	pthread_mutex_lock(&q->lk);
	while (!q->head && !*abort_flag) {
		struct timespec ts;
		struct timeval tv;
		gettimeofday(&tv, NULL);
		ts.tv_sec = tv.tv_sec;
		ts.tv_nsec = (tv.tv_usec + 100000) * 1000L;
		if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
		pthread_cond_timedwait(&q->cv, &q->lk, &ts);
	}
	if (q->head && !*abort_flag) {
		pnode *n = q->head;
		q->head = n->next;
		if (!q->head) q->tail = NULL;
		q->n--;
		r = n->pkt;
		free(n);
	}
	pthread_mutex_unlock(&q->lk);
	return r;
}

static void q_clear(pktq *q)
{
	pthread_mutex_lock(&q->lk);
	while (q->head) {
		pnode *n = q->head;
		q->head = n->next;
		av_packet_free(&n->pkt);
		free(n);
	}
	q->tail = NULL;
	q->n = 0;
	pthread_mutex_unlock(&q->lk);
}

static void q_wake(pktq *q)
{
	pthread_mutex_lock(&q->lk);
	pthread_cond_broadcast(&q->cv);
	pthread_mutex_unlock(&q->lk);
}

/* ---------- subtitles ---------- */

typedef struct {
	int x, y, w, h;
	uint32_t *bgra;
} subrect;

typedef struct {
	double start, end;
	int cw, ch;
	int n;
	subrect r[8];
} subpic;

/* ---------- player ---------- */

struct player {
	player_video_cb vcb;
	player_event_cb ecb;
	void *user;
	volatile int abort;
	pthread_t demux_thr, video_thr, audio_thr;
	int threads_started;

	/* TS input ring */
	uint8_t *ts;
	size_t ts_rd, ts_wr, ts_fill;
	pthread_mutex_t ts_lk;
	pthread_cond_t ts_cv;
	int no_data;

	AVFormatContext *fmt;
	pthread_mutex_t info_lk;
	int vidx, aidx, sidx;
	volatile int areq, sreq;
	char alang[8];
	player_track tracks[32];
	int ntracks;

	AVCodecContext *vdec, *adec, *sdec;
	pktq vq, aq;

	/* video */
	AVFilterGraph *graph;
	AVFilterContext *bsrc, *bsink;
	int g_w, g_h, g_fmt, g_sar_n, g_sar_d, g_deint;
	struct SwsContext *sws;
	int sws_sw, sws_sh, sws_sf, sws_dw, sws_dh;
#ifdef _WIN32
	HWND hwnd;
	uint8_t *bgra;
	size_t bgra_cap;
#else
	CVPixelBufferPoolRef pool;
	int pool_w, pool_h, pool_fmt;
	int sws_df;
#endif
	volatile int deint;
	int vw, vh, interlaced;
	double fps;
	int first_video_sent;

	/* audio */
#ifdef _WIN32
	HWAVEOUT wo;
	WAVEHDR wh[WO_BUFS];
	float *wbuf[WO_BUFS];
	HANDLE wev;
	pthread_t wthr;
	int wthr_started;
	volatile uint64_t submitted;
	void *au; /* non-NULL when the device is open */
#else
	AudioComponentInstance au;
#endif
	int au_started;
	float *ar;
	int ar_rd, ar_wr, ar_fill;
	double ar_wpts;      /* pts at ar_wr */
	int ar_valid;
	pthread_mutex_t ar_lk;
	pthread_cond_t ar_cv;
	volatile float volume;
	volatile int muted;
	struct SwrContext *swr;
	int first_audio_sent;
	double au_latency;

	/* clock fallback */
	int wall_mode;
	double wall_base;
	double first_video_wait;

	/* subtitles */
	volatile int subs_on;
	pthread_mutex_t sub_lk;
	subpic subs[MAX_SUBS];
	int nsubs;
};

static void emit(player *p, int ev)
{
	if (p->ecb) p->ecb(ev, p->user);
}

/* ---------- TS ring ---------- */

void player_feed(const uint8_t *data, size_t len, void *pp)
{
	player *p = pp;
	if (!p || p->abort) return;
	pthread_mutex_lock(&p->ts_lk);
	if (p->ts_fill + len <= TS_RING) {
		size_t first = TS_RING - p->ts_wr;
		if (first > len) first = len;
		memcpy(p->ts + p->ts_wr, data, first);
		memcpy(p->ts, data + first, len - first);
		p->ts_wr = (p->ts_wr + len) % TS_RING;
		p->ts_fill += len;
		pthread_cond_signal(&p->ts_cv);
	}
	pthread_mutex_unlock(&p->ts_lk);
}

static int read_cb(void *opaque, uint8_t *buf, int size)
{
	player *p = opaque;
	double waited = 0;
	pthread_mutex_lock(&p->ts_lk);
	while (p->ts_fill == 0 && !p->abort) {
		struct timespec ts;
		struct timeval tv;
		gettimeofday(&tv, NULL);
		ts.tv_sec = tv.tv_sec;
		ts.tv_nsec = (tv.tv_usec + 200000) * 1000L;
		if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
		pthread_cond_timedwait(&p->ts_cv, &p->ts_lk, &ts);
		waited += 0.2;
		if (waited >= 3.0 && !p->no_data) {
			p->no_data = 1;
			pthread_mutex_unlock(&p->ts_lk);
			emit(p, PLAYER_EV_NO_DATA);
			pthread_mutex_lock(&p->ts_lk);
		}
	}
	if (p->abort) {
		pthread_mutex_unlock(&p->ts_lk);
		return AVERROR_EOF;
	}
	size_t n = (size_t)size < p->ts_fill ? (size_t)size : p->ts_fill;
	size_t first = TS_RING - p->ts_rd;
	if (first > n) first = n;
	memcpy(buf, p->ts + p->ts_rd, first);
	memcpy(buf + first, p->ts, n - first);
	p->ts_rd = (p->ts_rd + n) % TS_RING;
	p->ts_fill -= n;
	int back = p->no_data;
	p->no_data = 0;
	pthread_mutex_unlock(&p->ts_lk);
	if (back) emit(p, PLAYER_EV_DATA_BACK);
	return (int)n;
}

static int interrupt_cb(void *opaque)
{
	player *p = opaque;
	return p->abort;
}

/* ---------- audio output ---------- */

static void au_fill(player *p, float *out, unsigned frames)
{
	float vol = p->muted ? 0.0f : p->volume;
	unsigned got = 0;
	pthread_mutex_lock(&p->ar_lk);
	while (got < frames && p->ar_fill > 0) {
		int chunk = AR_FRAMES - p->ar_rd;
		if (chunk > p->ar_fill) chunk = p->ar_fill;
		if (chunk > (int)(frames - got)) chunk = (int)(frames - got);
		const float *src = p->ar + p->ar_rd * 2;
		for (int i = 0; i < chunk * 2; i++) out[got * 2 + i] = src[i] * vol;
		p->ar_rd = (p->ar_rd + chunk) % AR_FRAMES;
		p->ar_fill -= chunk;
		got += (unsigned)chunk;
	}
	pthread_cond_signal(&p->ar_cv);
	pthread_mutex_unlock(&p->ar_lk);
	if (got < frames) memset(out + got * 2, 0, (frames - got) * 2 * sizeof(float));
}

#ifdef _WIN32
static void *wo_main(void *a)
{
	player *p = a;
	while (!p->abort) {
		for (int i = 0; i < WO_BUFS; i++) {
			WAVEHDR *h = &p->wh[i];
			if (h->dwUser == 0 || (h->dwFlags & WHDR_DONE)) {
				au_fill(p, p->wbuf[i], WO_FRAMES);
				h->dwFlags &= ~WHDR_DONE;
				h->dwUser = 1;
				waveOutWrite(p->wo, h, sizeof(WAVEHDR));
				p->submitted += WO_FRAMES;
			}
		}
		WaitForSingleObject(p->wev, 30);
	}
	return NULL;
}

static int au_open(player *p)
{
	WAVEFORMATEX f = {0};
	f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
	f.nChannels = 2;
	f.nSamplesPerSec = AR_RATE;
	f.wBitsPerSample = 32;
	f.nBlockAlign = 8;
	f.nAvgBytesPerSec = AR_RATE * 8;
	p->wev = CreateEvent(NULL, FALSE, FALSE, NULL);
	if (waveOutOpen(&p->wo, WAVE_MAPPER, &f, (DWORD_PTR)p->wev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
		CloseHandle(p->wev);
		return -1;
	}
	for (int i = 0; i < WO_BUFS; i++) {
		p->wbuf[i] = calloc(WO_FRAMES * 2, sizeof(float));
		memset(&p->wh[i], 0, sizeof(WAVEHDR));
		p->wh[i].lpData = (LPSTR)p->wbuf[i];
		p->wh[i].dwBufferLength = WO_FRAMES * 8;
		waveOutPrepareHeader(p->wo, &p->wh[i], sizeof(WAVEHDR));
	}
	p->au = p;
	p->au_latency = 0.03;
	return 0;
}

static void au_start(player *p)
{
	if (!p->wthr_started && pthread_create(&p->wthr, NULL, wo_main, p) == 0) p->wthr_started = 1;
}

static void au_close(player *p)
{
	if (!p->au) return;
	if (p->wthr_started) { SetEvent(p->wev); pthread_join(p->wthr, NULL); }
	waveOutReset(p->wo);
	for (int i = 0; i < WO_BUFS; i++) {
		waveOutUnprepareHeader(p->wo, &p->wh[i], sizeof(WAVEHDR));
		free(p->wbuf[i]);
	}
	waveOutClose(p->wo);
	CloseHandle(p->wev);
	p->au = NULL;
}

/* frames handed to the device but not yet played */
static double au_queued(player *p)
{
	MMTIME t;
	t.wType = TIME_SAMPLES;
	if (!p->au || waveOutGetPosition(p->wo, &t, sizeof t) != MMSYSERR_NOERROR || t.wType != TIME_SAMPLES) return 0;
	double q = (double)p->submitted - (double)t.u.sample;
	return q > 0 ? q / AR_RATE : 0;
}
#else
static OSStatus au_render(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
	UInt32 bus, UInt32 frames, AudioBufferList *io)
{
	(void)flags; (void)ts; (void)bus;
	au_fill(ref, io->mBuffers[0].mData, frames);
	return noErr;
}

static int au_open(player *p)
{
	AudioComponentDescription d = {0};
	d.componentType = kAudioUnitType_Output;
	d.componentSubType = kAudioUnitSubType_DefaultOutput;
	d.componentManufacturer = kAudioUnitManufacturer_Apple;
	AudioComponent comp = AudioComponentFindNext(NULL, &d);
	if (!comp || AudioComponentInstanceNew(comp, &p->au) != noErr) return -1;
	AudioStreamBasicDescription f = {0};
	f.mSampleRate = AR_RATE;
	f.mFormatID = kAudioFormatLinearPCM;
	f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
	f.mChannelsPerFrame = 2;
	f.mBitsPerChannel = 32;
	f.mBytesPerFrame = 8;
	f.mFramesPerPacket = 1;
	f.mBytesPerPacket = 8;
	AudioUnitSetProperty(p->au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
	AURenderCallbackStruct cb = {au_render, p};
	AudioUnitSetProperty(p->au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
	if (AudioUnitInitialize(p->au) != noErr) {
		AudioComponentInstanceDispose(p->au);
		p->au = NULL;
		return -1;
	}
	Float64 lat = 0;
	UInt32 sz = sizeof lat;
	if (AudioUnitGetProperty(p->au, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &lat, &sz) == noErr)
		p->au_latency = lat;
	p->au_latency += 0.02;
	return 0;
}

static void au_start(player *p) { AudioOutputUnitStart(p->au); }

static void au_close(player *p)
{
	if (!p->au) return;
	AudioOutputUnitStop(p->au);
	AudioUnitUninitialize(p->au);
	AudioComponentInstanceDispose(p->au);
	p->au = NULL;
}

static double au_queued(player *p) { (void)p; return 0; }
#endif

static double audio_clock(player *p)
{
	double c = NAN;
	pthread_mutex_lock(&p->ar_lk);
	if (p->ar_valid && p->au_started)
		c = p->ar_wpts - (double)p->ar_fill / AR_RATE - p->au_latency - au_queued(p);
	pthread_mutex_unlock(&p->ar_lk);
	return c;
}

static void ar_flush(player *p)
{
	pthread_mutex_lock(&p->ar_lk);
	p->ar_rd = p->ar_wr = p->ar_fill = 0;
	p->ar_valid = 0;
	pthread_mutex_unlock(&p->ar_lk);
}

static void ar_write(player *p, const float *data, int frames, double pts)
{
	int off = 0;
	pthread_mutex_lock(&p->ar_lk);
	if (!isnan(pts)) {
		double expect = p->ar_wpts;
		if (!p->ar_valid || fabs(pts - expect) > 0.3) {
			/* discontinuity: restart the clock from this frame */
			p->ar_wpts = pts;
			p->ar_valid = 1;
		}
	}
	while (off < frames && !p->abort) {
		int space = AR_FRAMES - p->ar_fill;
		if (space == 0) {
			struct timespec ts;
			struct timeval tv;
			gettimeofday(&tv, NULL);
			ts.tv_sec = tv.tv_sec;
			ts.tv_nsec = (tv.tv_usec + 50000) * 1000L;
			if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
			pthread_cond_timedwait(&p->ar_cv, &p->ar_lk, &ts);
			continue;
		}
		int chunk = frames - off;
		if (chunk > space) chunk = space;
		if (chunk > AR_FRAMES - p->ar_wr) chunk = AR_FRAMES - p->ar_wr;
		memcpy(p->ar + p->ar_wr * 2, data + off * 2, (size_t)chunk * 2 * sizeof(float));
		p->ar_wr = (p->ar_wr + chunk) % AR_FRAMES;
		p->ar_fill += chunk;
		p->ar_wpts += (double)chunk / AR_RATE;
		off += chunk;
	}
	int start = !p->au_started && p->ar_fill >= AR_RATE / 5;
	pthread_mutex_unlock(&p->ar_lk);
	if (start && p->au) {
		au_start(p);
		pthread_mutex_lock(&p->ar_lk);
		p->au_started = 1;
		pthread_mutex_unlock(&p->ar_lk);
		if (!p->first_audio_sent) { p->first_audio_sent = 1; emit(p, PLAYER_EV_FIRST_AUDIO); }
	}
}

/* ---------- decoders ---------- */

static AVCodecContext *open_dec(AVStream *st, int threads)
{
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	if (!codec) return NULL;
	AVCodecContext *c = avcodec_alloc_context3(codec);
	if (!c) return NULL;
	if (avcodec_parameters_to_context(c, st->codecpar) < 0) { avcodec_free_context(&c); return NULL; }
	c->pkt_timebase = st->time_base;
	c->thread_count = threads;
	if (codec->type == AVMEDIA_TYPE_VIDEO) {
		c->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;
		c->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT;
		c->error_concealment = FF_EC_GUESS_MVS | FF_EC_DEBLOCK;
	}
	/* audio: let decoders reject frames that fail CRC instead of decoding garbage */
	c->err_recognition = codec->type == AVMEDIA_TYPE_AUDIO ? AV_EF_CRCCHECK : 0;
	if (avcodec_open2(c, codec, NULL) < 0) { avcodec_free_context(&c); return NULL; }
	return c;
}

static void *audio_main(void *a)
{
	player *p = a;
	AVFrame *fr = av_frame_alloc();
	float *buf = NULL;
	int bufcap = 0;
	int cur = -1;
	int in_rate = 0, in_fmt = -1;
	AVChannelLayout in_layout = {0};
	while (!p->abort) {
		if (p->areq != cur) {
			/* (re)open the selected audio decoder */
			int want = p->areq;
			avcodec_free_context(&p->adec);
			swr_free(&p->swr);
			ar_flush(p);
			if (want >= 0 && want < (int)p->fmt->nb_streams)
				p->adec = open_dec(p->fmt->streams[want], 1);
			pthread_mutex_lock(&p->info_lk);
			p->aidx = p->adec ? want : -1;
			pthread_mutex_unlock(&p->info_lk);
			cur = want;
			q_clear(&p->aq);
		}
		AVPacket *pkt = q_get(&p->aq, &p->abort);
		if (!pkt) continue;
		if (!p->adec || pkt->stream_index != cur) { av_packet_free(&pkt); continue; }
		/* damaged audio is only crackle and can carry a bogus header: skip it */
		if (pkt->flags & AV_PKT_FLAG_CORRUPT) { av_packet_free(&pkt); continue; }
		if (avcodec_send_packet(p->adec, pkt) < 0) { av_packet_free(&pkt); continue; }
		av_packet_free(&pkt);
		while (!p->abort && avcodec_receive_frame(p->adec, fr) == 0) {
			/* sanity: every plane present, sane size */
			int nch = fr->ch_layout.nb_channels, okf = fr->nb_samples > 0 && fr->nb_samples < 65536
				&& nch > 0 && nch <= 8 && fr->sample_rate >= 8000 && fr->sample_rate <= 192000 && fr->extended_data;
			if (okf) {
				int planes = av_sample_fmt_is_planar(fr->format) ? nch : 1;
				for (int i = 0; i < planes; i++) if (!fr->extended_data[i]) { okf = 0; break; }
			}
			if (!okf) { av_frame_unref(fr); continue; }
			/* format changed (e.g. stereo -> mono): rebuild the resampler */
			if (p->swr && (fr->sample_rate != in_rate || fr->format != in_fmt
					|| av_channel_layout_compare(&fr->ch_layout, &in_layout) != 0))
				swr_free(&p->swr);
			if (!p->swr) {
				AVChannelLayout out = AV_CHANNEL_LAYOUT_STEREO;
				if (swr_alloc_set_opts2(&p->swr, &out, AV_SAMPLE_FMT_FLT, AR_RATE,
						&fr->ch_layout, fr->format, fr->sample_rate, 0, NULL) < 0 || swr_init(p->swr) < 0) {
					swr_free(&p->swr);
					av_frame_unref(fr);
					continue;
				}
				in_rate = fr->sample_rate;
				in_fmt = fr->format;
				av_channel_layout_uninit(&in_layout);
				av_channel_layout_copy(&in_layout, &fr->ch_layout);
			}
			int maxo = swr_get_out_samples(p->swr, fr->nb_samples) + 32;
			if (maxo > bufcap) {
				float *nb = realloc(buf, (size_t)maxo * 2 * sizeof(float));
				if (!nb) { av_frame_unref(fr); continue; }
				buf = nb;
				bufcap = maxo;
			}
			uint8_t *outp[1] = {(uint8_t *)buf};
			int n = swr_convert(p->swr, outp, maxo, (const uint8_t **)fr->extended_data, fr->nb_samples);
			double pts = NAN;
			if (fr->best_effort_timestamp != AV_NOPTS_VALUE)
				pts = fr->best_effort_timestamp * av_q2d(p->fmt->streams[cur]->time_base);
			if (n > 0) ar_write(p, buf, n, pts);
			av_frame_unref(fr);
		}
	}
	av_frame_free(&fr);
	av_channel_layout_uninit(&in_layout);
	free(buf);
	return NULL;
}

static void free_graph(player *p)
{
	avfilter_graph_free(&p->graph);
	p->bsrc = p->bsink = NULL;
}

static int make_graph(player *p, AVFrame *f, AVRational tb)
{
	char args[256];
	free_graph(p);
	p->graph = avfilter_graph_alloc();
	if (!p->graph) return -1;
	AVRational sar = f->sample_aspect_ratio.num ? f->sample_aspect_ratio : (AVRational){1, 1};
	snprintf(args, sizeof args, "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d",
		f->width, f->height, f->format, tb.num, tb.den, sar.num, sar.den);
	if (avfilter_graph_create_filter(&p->bsrc, avfilter_get_by_name("buffer"), "in", args, NULL, p->graph) < 0 ||
	    avfilter_graph_create_filter(&p->bsink, avfilter_get_by_name("buffersink"), "out", NULL, NULL, p->graph) < 0) {
		free_graph(p);
		return -1;
	}
	AVFilterInOut *outputs = avfilter_inout_alloc(), *inputs = avfilter_inout_alloc();
	outputs->name = av_strdup("in");
	outputs->filter_ctx = p->bsrc;
	outputs->pad_idx = 0;
	outputs->next = NULL;
	inputs->name = av_strdup("out");
	inputs->filter_ctx = p->bsink;
	inputs->pad_idx = 0;
	inputs->next = NULL;
	const char *desc = p->deint ? "bwdif=mode=send_field:parity=auto:deint=interlaced" : "null";
	int r = avfilter_graph_parse_ptr(p->graph, desc, &inputs, &outputs, NULL);
	avfilter_inout_free(&inputs);
	avfilter_inout_free(&outputs);
	if (r < 0 || avfilter_graph_config(p->graph, NULL) < 0) {
		free_graph(p);
		return -1;
	}
	p->g_w = f->width; p->g_h = f->height; p->g_fmt = f->format;
	p->g_sar_n = sar.num; p->g_sar_d = sar.den; p->g_deint = p->deint;
	return 0;
}

static void overlay_subs(player *p, uint8_t *dst, int stride, int w, int h, double t)
{
	if (!p->subs_on) return;
	pthread_mutex_lock(&p->sub_lk);
	for (int i = 0; i < p->nsubs; i++) {
		subpic *s = &p->subs[i];
		if (t < s->start || t >= s->end) continue;
		int cw = s->cw > 0 ? s->cw : 720, ch = s->ch > 0 ? s->ch : 576;
		for (int k = 0; k < s->n; k++) {
			subrect *r = &s->r[k];
			int dx0 = r->x * w / cw, dy0 = r->y * h / ch;
			int dw = r->w * w / cw, dh = r->h * h / ch;
			for (int y = 0; y < dh; y++) {
				int yy = dy0 + y;
				if (yy < 0 || yy >= h) continue;
				int sy = y * r->h / (dh ? dh : 1);
				uint8_t *row = dst + (size_t)yy * stride;
				for (int x = 0; x < dw; x++) {
					int xx = dx0 + x;
					if (xx < 0 || xx >= w) continue;
					int sx = x * r->w / (dw ? dw : 1);
					uint32_t c = r->bgra[sy * r->w + sx];
					unsigned a = c >> 24;
					if (!a) continue;
					uint8_t *px = row + xx * 4;
					px[0] = (uint8_t)((((c) & 0xff) * a + px[0] * (255 - a)) / 255);
					px[1] = (uint8_t)((((c >> 8) & 0xff) * a + px[1] * (255 - a)) / 255);
					px[2] = (uint8_t)((((c >> 16) & 0xff) * a + px[2] * (255 - a)) / 255);
				}
			}
		}
	}
	pthread_mutex_unlock(&p->sub_lk);
}

#ifndef _WIN32
static int subs_visible(player *p, double t)
{
	if (!p->subs_on) return 0;
	int v = 0;
	pthread_mutex_lock(&p->sub_lk);
	for (int i = 0; i < p->nsubs && !v; i++)
		if (t >= p->subs[i].start && t < p->subs[i].end && p->subs[i].n > 0) v = 1;
	pthread_mutex_unlock(&p->sub_lk);
	return v;
}
#endif

static void deliver(player *p, AVFrame *f, double t)
{
	/* wait for the presentation time */
	for (;;) {
		if (p->abort) return;
		double clk = audio_clock(p);
		if (isnan(clk)) {
			if (p->first_video_wait == 0) p->first_video_wait = now_sec();
			int audio_expected = p->aidx >= 0 || p->areq >= 0;
			if (!audio_expected || now_sec() - p->first_video_wait > 1.5) {
				if (!p->wall_mode) { p->wall_mode = 1; p->wall_base = now_sec() - t; }
				clk = now_sec() - p->wall_base;
			} else {
				usleep(10000);
				continue;
			}
		} else {
			p->wall_mode = 0;
			p->first_video_wait = 0;
		}
		double diff = t - clk;
		if (diff > 3.0 || diff < -3.0) {
			/* timestamp jump: re-anchor */
			if (p->wall_mode) p->wall_base = now_sec() - t;
			break;
		}
		if (diff < -0.2) return; /* too late, drop */
		if (diff <= 0.004) break;
		usleep((useconds_t)((diff > 0.02 ? 0.02 : diff) * 1e6));
	}

	/* square-pixel output size */
	int w = f->width, h = f->height;
	AVRational sar = f->sample_aspect_ratio;
	int ow = w, oh = h;
	if (sar.num > 0 && sar.den > 0 && sar.num != sar.den)
		ow = (int)lrint((double)w * sar.num / sar.den);
	if (ow > 2560) { oh = (int)((double)oh * 2560 / ow); ow = 2560; }
	ow &= ~1; oh &= ~1;
	if (ow < 2 || oh < 2) return;

#ifdef _WIN32
	/* scale straight to the window size (aspect fit) and blit with GDI */
	HWND hwnd = p->hwnd;
	if (!hwnd || !IsWindow(hwnd)) return;
	RECT rc;
	GetClientRect(hwnd, &rc);
	int cw = rc.right - rc.left, chh = rc.bottom - rc.top;
	if (cw < 4 || chh < 4) return;
	int dw = cw, dh = (int)((double)cw * oh / ow);
	if (dh > chh) { dh = chh; dw = (int)((double)chh * ow / oh); }
	dw &= ~1; dh &= ~1;
	if (dw < 2 || dh < 2) return;
	if (!p->sws || p->sws_sw != w || p->sws_sh != h || p->sws_sf != f->format || p->sws_dw != dw || p->sws_dh != dh) {
		sws_freeContext(p->sws);
		p->sws = sws_getContext(w, h, f->format, dw, dh, AV_PIX_FMT_BGRA, SWS_BICUBIC, NULL, NULL, NULL);
		p->sws_sw = w; p->sws_sh = h; p->sws_sf = f->format; p->sws_dw = dw; p->sws_dh = dh;
		if (!p->sws) return;
	}
	size_t need = (size_t)dw * dh * 4;
	if (need > p->bgra_cap) {
		uint8_t *nb = realloc(p->bgra, need);
		if (!nb) return;
		p->bgra = nb;
		p->bgra_cap = need;
	}
	uint8_t *dst[4] = {p->bgra, NULL, NULL, NULL};
	int dstride[4] = {dw * 4, 0, 0, 0};
	sws_scale(p->sws, (const uint8_t *const *)f->data, f->linesize, 0, h, dst, dstride);
	overlay_subs(p, p->bgra, dw * 4, dw, dh, t);
	BITMAPINFO bi;
	memset(&bi, 0, sizeof bi);
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = dw;
	bi.bmiHeader.biHeight = -dh;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	int x0 = (cw - dw) / 2, y0 = (chh - dh) / 2;
	HDC dc = GetDC(hwnd);
	if (dc) {
		if (x0 > 0) { PatBlt(dc, 0, 0, x0, chh, BLACKNESS); PatBlt(dc, x0 + dw, 0, cw - x0 - dw, chh, BLACKNESS); }
		if (y0 > 0) { PatBlt(dc, 0, 0, cw, y0, BLACKNESS); PatBlt(dc, 0, y0 + dh, cw, chh - y0 - dh, BLACKNESS); }
		SetDIBitsToDevice(dc, x0, y0, (DWORD)dw, (DWORD)dh, 0, 0, 0, (UINT)dh, p->bgra, &bi, DIB_RGB_COLORS);
		ReleaseDC(hwnd, dc);
	}
#else
	/* Hand the layer 4:2:0 video (NV12) and let the GPU convert it to RGB: no per-pixel colour conversion on the CPU and
	   less than half the memory traffic. BGRA only while a subtitle is on screen, because it is drawn into the picture. */
	int rgb = subs_visible(p, t);
	int dfmt = rgb ? AV_PIX_FMT_BGRA : AV_PIX_FMT_NV12;
	if (!p->sws || p->sws_sw != w || p->sws_sh != h || p->sws_sf != f->format || p->sws_dw != ow || p->sws_dh != oh || p->sws_df != dfmt) {
		sws_freeContext(p->sws);
		p->sws = sws_getContext(w, h, f->format, ow, oh, dfmt, SWS_BICUBIC, NULL, NULL, NULL);
		p->sws_sw = w; p->sws_sh = h; p->sws_sf = f->format; p->sws_dw = ow; p->sws_dh = oh; p->sws_df = dfmt;
		if (!p->sws) return;
	}
	int cvfmt = rgb ? kCVPixelFormatType_32BGRA :
		(f->color_range == AVCOL_RANGE_JPEG ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
	if (!p->pool || p->pool_w != ow || p->pool_h != oh || p->pool_fmt != cvfmt) {
		if (p->pool) CVPixelBufferPoolRelease(p->pool);
		p->pool = NULL;
		CFMutableDictionaryRef attrs = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		int fmtv = cvfmt;
		CFNumberRef nf = CFNumberCreate(NULL, kCFNumberIntType, &fmtv);
		CFNumberRef nw = CFNumberCreate(NULL, kCFNumberIntType, &ow);
		CFNumberRef nh = CFNumberCreate(NULL, kCFNumberIntType, &oh);
		CFDictionaryRef io = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFDictionarySetValue(attrs, kCVPixelBufferPixelFormatTypeKey, nf);
		CFDictionarySetValue(attrs, kCVPixelBufferWidthKey, nw);
		CFDictionarySetValue(attrs, kCVPixelBufferHeightKey, nh);
		CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, io);
		CVPixelBufferPoolCreate(NULL, NULL, attrs, &p->pool);
		CFRelease(nf); CFRelease(nw); CFRelease(nh); CFRelease(io); CFRelease(attrs);
		p->pool_w = ow; p->pool_h = oh; p->pool_fmt = cvfmt;
		if (!p->pool) return;
	}
	CVPixelBufferRef pb = NULL;
	if (CVPixelBufferPoolCreatePixelBuffer(NULL, p->pool, &pb) != kCVReturnSuccess || !pb) return;
	CVPixelBufferLockBaseAddress(pb, 0);
	uint8_t *dst[4] = {NULL, NULL, NULL, NULL};
	int dstride[4] = {0, 0, 0, 0};
	if (rgb) {
		dst[0] = CVPixelBufferGetBaseAddress(pb);
		dstride[0] = (int)CVPixelBufferGetBytesPerRow(pb);
	} else {
		for (int i = 0; i < 2; i++) {
			dst[i] = CVPixelBufferGetBaseAddressOfPlane(pb, i);
			dstride[i] = (int)CVPixelBufferGetBytesPerRowOfPlane(pb, i);
		}
	}
	sws_scale(p->sws, (const uint8_t *const *)f->data, f->linesize, 0, h, dst, dstride);
	if (rgb) overlay_subs(p, dst[0], dstride[0], ow, oh, t);
	CVPixelBufferUnlockBaseAddress(pb, 0);
	if (!rgb) {
		/* colour matrix, primaries and transfer for the GPU conversion; the picture is already scaled to square pixels */
		AVFrame meta = *f;
		meta.sample_aspect_ratio = (AVRational){1, 1};
		av_vt_pixbuf_set_attachments(NULL, pb, &meta);
	}
	if (p->vcb) p->vcb(pb, p->user);
	CVPixelBufferRelease(pb);
#endif
	if (!p->first_video_sent) { p->first_video_sent = 1; emit(p, PLAYER_EV_FIRST_VIDEO); }
}

static void *video_main(void *a)
{
	player *p = a;
	AVFrame *fr = av_frame_alloc(), *ff = av_frame_alloc();
	AVRational tb = p->fmt->streams[p->vidx]->time_base;
	while (!p->abort) {
		AVPacket *pkt = q_get(&p->vq, &p->abort);
		if (!pkt) continue;
		if (avcodec_send_packet(p->vdec, pkt) < 0) { av_packet_free(&pkt); continue; }
		av_packet_free(&pkt);
		while (!p->abort && avcodec_receive_frame(p->vdec, fr) == 0) {
			int il = (fr->flags & AV_FRAME_FLAG_INTERLACED) ? 1 : 0;
			pthread_mutex_lock(&p->info_lk);
			p->vw = fr->width; p->vh = fr->height;
			if (il) p->interlaced = 1;
			pthread_mutex_unlock(&p->info_lk);
			if (!p->graph || fr->width != p->g_w || fr->height != p->g_h || fr->format != p->g_fmt || p->deint != p->g_deint) {
				if (make_graph(p, fr, tb) < 0) { av_frame_unref(fr); continue; }
			}
			fr->pts = fr->best_effort_timestamp;
			if (av_buffersrc_add_frame_flags(p->bsrc, fr, AV_BUFFERSRC_FLAG_KEEP_REF) < 0) {
				free_graph(p);
				av_frame_unref(fr);
				continue;
			}
			av_frame_unref(fr);
			while (!p->abort && av_buffersink_get_frame(p->bsink, ff) >= 0) {
				AVRational otb = av_buffersink_get_time_base(p->bsink);
				double t = ff->pts == AV_NOPTS_VALUE ? NAN : ff->pts * av_q2d(otb);
				if (!isnan(t)) deliver(p, ff, t);
				av_frame_unref(ff);
			}
		}
	}
	av_frame_free(&fr);
	av_frame_free(&ff);
	return NULL;
}

/* ---------- subtitles ---------- */

static void sub_add(player *p, AVSubtitle *s, double pts, int cw, int ch)
{
	double start = pts + s->start_display_time / 1000.0;
	double end = s->end_display_time ? pts + s->end_display_time / 1000.0 : start + 20.0;
	pthread_mutex_lock(&p->sub_lk);
	/* a new page ends the previous ones */
	for (int i = 0; i < p->nsubs; i++)
		if (p->subs[i].end > start) p->subs[i].end = start;
	/* drop expired */
	int j = 0;
	for (int i = 0; i < p->nsubs; i++) {
		if (p->subs[i].end <= p->subs[i].start || p->subs[i].end < start - 30) {
			for (int k = 0; k < p->subs[i].n; k++) free(p->subs[i].r[k].bgra);
			continue;
		}
		p->subs[j++] = p->subs[i];
	}
	p->nsubs = j;
	if (s->num_rects > 0) {
		if (p->nsubs == MAX_SUBS) {
			for (int k = 0; k < p->subs[0].n; k++) free(p->subs[0].r[k].bgra);
			memmove(p->subs, p->subs + 1, sizeof(subpic) * (MAX_SUBS - 1));
			p->nsubs--;
		}
		subpic *sp = &p->subs[p->nsubs];
		memset(sp, 0, sizeof *sp);
		sp->start = start; sp->end = end; sp->cw = cw; sp->ch = ch;
		for (unsigned i = 0; i < s->num_rects && sp->n < 8; i++) {
			AVSubtitleRect *r = s->rects[i];
			if (r->type != SUBTITLE_BITMAP || r->w <= 0 || r->h <= 0 || !r->data[0] || !r->data[1]) continue;
			subrect *o = &sp->r[sp->n];
			o->x = r->x; o->y = r->y; o->w = r->w; o->h = r->h;
			o->bgra = malloc((size_t)r->w * r->h * 4);
			if (!o->bgra) continue;
			const uint32_t *pal = (const uint32_t *)r->data[1];
			for (int y = 0; y < r->h; y++)
				for (int x = 0; x < r->w; x++)
					o->bgra[y * r->w + x] = pal[r->data[0][y * r->linesize[0] + x]];
			sp->n++;
		}
		if (sp->n) p->nsubs++;
	}
	pthread_mutex_unlock(&p->sub_lk);
}

static void subs_clear(player *p)
{
	pthread_mutex_lock(&p->sub_lk);
	for (int i = 0; i < p->nsubs; i++)
		for (int k = 0; k < p->subs[i].n; k++) free(p->subs[i].r[k].bgra);
	p->nsubs = 0;
	pthread_mutex_unlock(&p->sub_lk);
}

/* ---------- demux ---------- */

static void collect_tracks(player *p)
{
	pthread_mutex_lock(&p->info_lk);
	p->ntracks = 0;
	for (unsigned i = 0; i < p->fmt->nb_streams && p->ntracks < 32; i++) {
		AVStream *st = p->fmt->streams[i];
		int kind = 0;
		if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) kind = 1;
		else if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) kind = 2;
		else if (st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE && st->codecpar->codec_id == AV_CODEC_ID_DVB_SUBTITLE) kind = 3;
		if (!kind) continue;
		if (kind == 2 && (st->codecpar->sample_rate == 0 || st->codecpar->ch_layout.nb_channels == 0)) continue;
		player_track *t = &p->tracks[p->ntracks++];
		memset(t, 0, sizeof *t);
		t->index = (int)i;
		t->pid = st->id;
		t->kind = kind;
		snprintf(t->codec, sizeof t->codec, "%s", avcodec_get_name(st->codecpar->codec_id));
		AVDictionaryEntry *e = av_dict_get(st->metadata, "language", NULL, 0);
		if (e) snprintf(t->lang, sizeof t->lang, "%s", e->value);
		t->channels = st->codecpar->ch_layout.nb_channels;
		t->audio_description = (st->disposition & (AV_DISPOSITION_VISUAL_IMPAIRED | AV_DISPOSITION_DESCRIPTIONS)) ? 1 : 0;
		t->width = st->codecpar->width;
		t->height = st->codecpar->height;
	}
	pthread_mutex_unlock(&p->info_lk);
}

static int pick_audio(player *p)
{
	int best = -1;
	if (p->alang[0]) {
		for (unsigned i = 0; i < p->fmt->nb_streams; i++) {
			AVStream *st = p->fmt->streams[i];
			if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || !st->codecpar->sample_rate) continue;
			if (st->disposition & AV_DISPOSITION_VISUAL_IMPAIRED) continue;
			AVDictionaryEntry *e = av_dict_get(st->metadata, "language", NULL, 0);
			if (e && strncmp(e->value, p->alang, 3) == 0) { best = (int)i; break; }
		}
	}
	if (best < 0) best = av_find_best_stream(p->fmt, AVMEDIA_TYPE_AUDIO, -1, p->vidx, NULL, 0);
	return best;
}

static void *demux_main(void *a)
{
	player *p = a;
	AVDictionary *opts = NULL;
	uint8_t *iobuf = av_malloc(65536);
	AVIOContext *io = avio_alloc_context(iobuf, 65536, 0, p, read_cb, NULL, NULL);
	p->fmt = avformat_alloc_context();
	p->fmt->pb = io;
	p->fmt->flags |= AVFMT_FLAG_CUSTOM_IO; /* keep corrupt packets: decoders conceal errors on weak signals */
	p->fmt->interrupt_callback.callback = interrupt_cb;
	p->fmt->interrupt_callback.opaque = p;
	av_dict_set(&opts, "probesize", "3000000", 0);
	av_dict_set(&opts, "analyzeduration", "2000000", 0);
	const AVInputFormat *ifmt = av_find_input_format("mpegts");
	if (avformat_open_input(&p->fmt, NULL, ifmt, &opts) < 0) {
		av_dict_free(&opts);
		p->fmt = NULL;
		if (!p->abort) emit(p, PLAYER_EV_OPEN_FAILED);
		goto done_io;
	}
	av_dict_free(&opts);
	avformat_find_stream_info(p->fmt, NULL);
	if (p->abort) goto done_fmt;

	p->vidx = av_find_best_stream(p->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	if (p->vidx >= 0) {
#ifdef _WIN32
		p->vdec = open_dec(p->fmt->streams[p->vidx], 0);
#else
		/* One decoding thread: on Apple silicon a single core decodes 1080i H.264 several times faster than real time,
		   and frame threading only adds wake-ups and hand-overs (about 18 % more CPU cycles in tests). */
		p->vdec = open_dec(p->fmt->streams[p->vidx], 1);
#endif
		if (!p->vdec) p->vidx = -1;
	}
	p->areq = pick_audio(p);
	p->aidx = -1;
	collect_tracks(p);
	emit(p, PLAYER_EV_STREAMS);

	for (unsigned i = 0; i < p->fmt->nb_streams; i++)
		p->fmt->streams[i]->discard = AVDISCARD_NONE;

	q_init(&p->vq);
	q_init(&p->aq);
	if (au_open(p) < 0) p->au = NULL;
	if (p->vidx >= 0) pthread_create(&p->video_thr, NULL, video_main, p);
	pthread_create(&p->audio_thr, NULL, audio_main, p);
	p->threads_started = 1;

	AVPacket *pkt = av_packet_alloc();
	int cur_sub = -1;
	unsigned nstreams = p->fmt->nb_streams;
	int naudio_usable = -1;
	while (!p->abort) {
		int r = av_read_frame(p->fmt, pkt);
		if (r < 0) {
			if (r == AVERROR_EOF || p->abort) break;
			continue;
		}
		if (p->fmt->nb_streams != nstreams) {
			nstreams = p->fmt->nb_streams;
			collect_tracks(p);
			emit(p, PLAYER_EV_STREAMS);
		}
		/* A second audio PID (another language, audio description) is listed in the PMT from the
		 * start, so nb_streams never changes, but it carries no codec parameters until its first
		 * packets arrive — collect_tracks() skips param-less audio, so it would never show up and
		 * the track menu would stay disabled. Re-collect whenever the count of audio streams that
		 * now have usable parameters changes. */
		{
			int usable = 0;
			for (unsigned i = 0; i < p->fmt->nb_streams; i++) {
				AVCodecParameters *cp = p->fmt->streams[i]->codecpar;
				if (cp->codec_type == AVMEDIA_TYPE_AUDIO && cp->sample_rate > 0 && cp->ch_layout.nb_channels > 0)
					usable++;
			}
			if (usable != naudio_usable) {
				naudio_usable = usable;
				collect_tracks(p);
				emit(p, PLAYER_EV_STREAMS);
			}
		}
		int si = pkt->stream_index;
		if (si == p->vidx) {
			/* keep the video queue bounded if the display stalls */
			if (p->vq.n < 600) q_put(&p->vq, av_packet_clone(pkt));
		} else if (si == p->areq) {
			if (p->aq.n < 600) q_put(&p->aq, av_packet_clone(pkt));
		} else if (si == p->sreq && p->subs_on) {
			if (cur_sub != si) {
				avcodec_free_context(&p->sdec);
				subs_clear(p);
				p->sdec = open_dec(p->fmt->streams[si], 1);
				cur_sub = si;
				pthread_mutex_lock(&p->info_lk);
				p->sidx = p->sdec ? si : -1;
				pthread_mutex_unlock(&p->info_lk);
			}
			if (p->sdec) {
				AVSubtitle sub;
				int got = 0;
				if (avcodec_decode_subtitle2(p->sdec, &sub, &got, pkt) >= 0 && got) {
					double pts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts * av_q2d(p->fmt->streams[si]->time_base) : NAN;
					if (!isnan(pts) && sub.format == 0)
						sub_add(p, &sub, pts, p->sdec->width, p->sdec->height);
					avsubtitle_free(&sub);
				}
			}
		}
		av_packet_unref(pkt);
	}
	av_packet_free(&pkt);

	p->abort = 1;
	q_wake(&p->vq);
	q_wake(&p->aq);
	pthread_mutex_lock(&p->ar_lk);
	pthread_cond_broadcast(&p->ar_cv);
	pthread_mutex_unlock(&p->ar_lk);
	if (p->vidx >= 0) pthread_join(p->video_thr, NULL);
	pthread_join(p->audio_thr, NULL);
	au_close(p);
	q_clear(&p->vq);
	q_clear(&p->aq);
	avcodec_free_context(&p->vdec);
	avcodec_free_context(&p->adec);
	avcodec_free_context(&p->sdec);
	free_graph(p);
	swr_free(&p->swr);
	sws_freeContext(p->sws);
	p->sws = NULL;
#ifdef _WIN32
	free(p->bgra);
	p->bgra = NULL;
#else
	if (p->pool) CVPixelBufferPoolRelease(p->pool);
	p->pool = NULL;
#endif
	subs_clear(p);
done_fmt:
	if (p->fmt) {
		AVIOContext *pb = p->fmt->pb;
		avformat_close_input(&p->fmt);
		io = pb;
	}
done_io:
	if (io) {
		av_freep(&io->buffer);
		avio_context_free(&io);
	}
	return NULL;
}

/* ---------- API ---------- */

player *player_create(player_video_cb vcb, player_event_cb ecb, void *user)
{
	player *p = calloc(1, sizeof *p);
	if (!p) return NULL;
	p->vcb = vcb;
	p->ecb = ecb;
	p->user = user;
	p->ts = malloc(TS_RING);
	p->ar = calloc(AR_FRAMES * 2, sizeof(float));
	if (!p->ts || !p->ar) { free(p->ts); free(p->ar); free(p); return NULL; }
	pthread_mutex_init(&p->ts_lk, NULL);
	pthread_cond_init(&p->ts_cv, NULL);
	pthread_mutex_init(&p->ar_lk, NULL);
	pthread_cond_init(&p->ar_cv, NULL);
	pthread_mutex_init(&p->info_lk, NULL);
	pthread_mutex_init(&p->sub_lk, NULL);
	p->volume = 1.0f;
	p->deint = 1;
	p->vidx = p->aidx = p->sidx = -1;
	p->areq = -1;
	p->sreq = -1;
	av_log_set_level(AV_LOG_QUIET);
	pthread_create(&p->demux_thr, NULL, demux_main, p);
	return p;
}

void player_destroy(player *p)
{
	if (!p) return;
	p->abort = 1;
	pthread_mutex_lock(&p->ts_lk);
	pthread_cond_broadcast(&p->ts_cv);
	pthread_mutex_unlock(&p->ts_lk);
	pthread_join(p->demux_thr, NULL);
	free(p->ts);
	free(p->ar);
	free(p);
}

void player_set_window(player *p, void *hwnd)
{
#ifdef _WIN32
	if (p) p->hwnd = (HWND)hwnd;
#else
	(void)p; (void)hwnd;
#endif
}

void player_set_volume(player *p, float v) { if (p) p->volume = v < 0 ? 0 : (v > 2 ? 2 : v); }
void player_set_muted(player *p, int m) { if (p) p->muted = m; }
void player_set_deinterlace(player *p, int on) { if (p) p->deint = on; }

void player_set_subtitles(player *p, int on)
{
	if (!p) return;
	p->subs_on = on;
	if (on && p->sreq < 0) {
		pthread_mutex_lock(&p->info_lk);
		for (int i = 0; i < p->ntracks; i++)
			if (p->tracks[i].kind == 3) { p->sreq = p->tracks[i].index; break; }
		pthread_mutex_unlock(&p->info_lk);
	}
	if (!on) subs_clear(p);
}

void player_set_audio_language(player *p, const char *lang)
{
	if (!p) return;
	snprintf(p->alang, sizeof p->alang, "%s", lang ? lang : "");
}

int player_get_tracks(player *p, player_track *out, int max)
{
	if (!p) return 0;
	pthread_mutex_lock(&p->info_lk);
	int n = p->ntracks < max ? p->ntracks : max;
	memcpy(out, p->tracks, sizeof(player_track) * (size_t)n);
	pthread_mutex_unlock(&p->info_lk);
	return n;
}

void player_select_audio(player *p, int idx) { if (p) p->areq = idx; }

void player_select_subtitle(player *p, int idx)
{
	if (!p) return;
	subs_clear(p);
	p->sreq = idx;
	p->subs_on = idx >= 0;
}

int player_current_audio(player *p)
{
	if (!p) return -1;
	pthread_mutex_lock(&p->info_lk);
	int a = p->aidx >= 0 ? p->aidx : p->areq;
	pthread_mutex_unlock(&p->info_lk);
	return a;
}

int player_current_subtitle(player *p)
{
	if (!p) return -1;
	return p->subs_on ? p->sreq : -1;
}

void player_video_info(player *p, int *w, int *h, double *fps, int *interlaced)
{
	if (!p) return;
	pthread_mutex_lock(&p->info_lk);
	if (w) *w = p->vw;
	if (h) *h = p->vh;
	if (fps) *fps = 0;
	if (interlaced) *interlaced = p->interlaced;
	pthread_mutex_unlock(&p->info_lk);
}
