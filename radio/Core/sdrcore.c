/*
 * sdrcore - general radio receiver for RTL-SDR. GPL-2.0-or-later
 *
 * IQ 1.92 MS/s -> NCO shift -> FIR /4 (480k) -> FIR /2 (240k)
 *   WFM: FM discriminator -> MPX: mono, 19 kHz pilot PLL, stereo (38 kHz), RDS (57 kHz BPSK)
 *   NFM/AM/SSB/CW: FIR /5 -> 48k channel filter -> demod
 * Audio: 48 kHz stereo float -> CoreAudio (macOS) / waveOut (Windows)
 */
#include "sdrcore.h"
#include "rdstables.h"
#include "adsb.h"
#include "digital.h"
#include "lrpt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <complex.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/time.h>
#include "rtl-sdr.h"
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#ifndef WAVE_FORMAT_IEEE_FLOAT
#define WAVE_FORMAT_IEEE_FLOAT 0x0003
#endif
#elif defined(__ANDROID__)
#include <aaudio/AAudio.h>
#else
#include <AudioToolbox/AudioToolbox.h>
#endif

typedef float complex cf;

#define FS 1920000
#define FS2 240000
#define AR 48000
#define OFFSET 300000
#define SPEC_N 2048
#define AUD_FRAMES (AR * 2)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---------------- FIR helpers ---------------- */

typedef struct {
	int n, dec, cnt, pos;
	float *h;
	cf *buf;
} firc;

typedef struct {
	int n, dec, cnt, pos;
	float *h;
	float *buf;
} firr;

static void design_lp(float *h, int n, double cutoff_norm) /* cutoff as fraction of fs */
{
	double sum = 0;
	for (int i = 0; i < n; i++) {
		int m = i - (n - 1) / 2;
		double x = (n % 2) ? m : (i - (n - 1) / 2.0);
		double s = x == 0 ? 2 * cutoff_norm : sin(2 * M_PI * cutoff_norm * x) / (M_PI * x);
		double w = 0.42 - 0.5 * cos(2 * M_PI * i / (n - 1)) + 0.08 * cos(4 * M_PI * i / (n - 1));
		h[i] = (float)(s * w);
		sum += h[i];
	}
	for (int i = 0; i < n; i++) h[i] /= (float)sum;
}

static void firc_init(firc *f, int n, int dec, double cutoff)
{
	free(f->h); free(f->buf);
	f->n = n; f->dec = dec; f->cnt = 0; f->pos = 0;
	f->h = malloc(sizeof(float) * n);
	f->buf = calloc((size_t)n * 2, sizeof(cf));
	design_lp(f->h, n, cutoff);
}

static inline int firc_push(firc *f, cf x, cf *out)
{
	f->buf[f->pos] = x;
	f->buf[f->pos + f->n] = x;
	f->pos++;
	if (f->pos == f->n) f->pos = 0;
	if (++f->cnt < f->dec) return 0;
	f->cnt = 0;
	const cf *b = f->buf + f->pos;
	float re = 0, im = 0;
	for (int k = 0; k < f->n; k++) { re += f->h[k] * crealf(b[k]); im += f->h[k] * cimagf(b[k]); }
	*out = re + im * I;
	return 1;
}

static void firr_init(firr *f, int n, int dec, double cutoff)
{
	free(f->h); free(f->buf);
	f->n = n; f->dec = dec; f->cnt = 0; f->pos = 0;
	f->h = malloc(sizeof(float) * n);
	f->buf = calloc((size_t)n * 2, sizeof(float));
	design_lp(f->h, n, cutoff);
}

static inline int firr_push(firr *f, float x, float *out)
{
	f->buf[f->pos] = x;
	f->buf[f->pos + f->n] = x;
	f->pos++;
	if (f->pos == f->n) f->pos = 0;
	if (++f->cnt < f->dec) return 0;
	f->cnt = 0;
	const float *b = f->buf + f->pos;
	float acc = 0;
	for (int k = 0; k < f->n; k++) acc += f->h[k] * b[k];
	*out = acc;
	return 1;
}

static void fft(cf *x, int n)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) { cf t = x[i]; x[i] = x[j]; x[j] = t; }
	}
	for (int len = 2; len <= n; len <<= 1) {
		double a = -2 * M_PI / len;
		cf w = (float)cos(a) + (float)sin(a) * I;
		for (int i = 0; i < n; i += len) {
			cf u = 1;
			for (int k = 0; k < len / 2; k++) {
				cf p = x[i + k], q = x[i + k + len / 2] * u;
				x[i + k] = p + q;
				x[i + k + len / 2] = p - q;
				u *= w;
			}
		}
	}
}

/* ---------------- RDS ---------------- */

typedef struct {
	/* demod */
	double nco, nco_step;
	firc lp;               /* 240k -> 24k */
	double cphase, cfreq;  /* Costas */
	float hist[64];
	int hpos;
	double bitpos, T;
	int prev_bit;
	/* blocks */
	uint32_t reg;
	unsigned bits;
	int synced, expect, blk_ok_mask, bad_run;
	unsigned last_hit_bits;
	int last_hit_type;
	uint16_t blk[4];
	int blk_good[4];
	/* decoded */
	unsigned groups, bad_blocks;
	int has_pi;
	uint16_t pi;
	int pty, tp, ta, ms;
	uint8_t ps[8], ps_done[8];
	int ps_mask;
	uint8_t ps_full[8];
	int ps_valid;
	uint8_t rt[64];
	int rt_mask, rt_ab, rt_len;
	int has_ct, ct_y, ct_mo, ct_d, ct_h, ct_mi, ct_off;
	int af[25], naf;
} rds_t;

static const uint16_t rds_offset[5] = {0x0FC, 0x198, 0x168, 0x1B4, 0x350}; /* A B C D C' */

static uint16_t rds_syndrome(uint32_t v)
{
	/* remainder of 26-bit word divided by g(x) = x^10+x^8+x^7+x^5+x^4+x^3+1 */
	for (int i = 25; i >= 10; i--)
		if (v & (1u << i)) v ^= 0x5B9u << (i - 10);
	return (uint16_t)(v & 0x3FF);
}

static void rds_reset(rds_t *r)
{
	firc lp = r->lp;
	memset(r, 0, sizeof *r);
	r->lp = lp;
	r->nco_step = 2 * M_PI * 57000.0 / FS2;
	r->T = 24000.0 / 1187.5;
	r->pty = -1;
}

static void rds_add_af(rds_t *r, int code)
{
	if (code < 1 || code > 204) return;
	int khz = 87500 + code * 100;
	for (int i = 0; i < r->naf; i++) if (r->af[i] == khz) return;
	if (r->naf < 25) r->af[r->naf++] = khz;
}

static void rds_group(rds_t *r)
{
	uint16_t A = r->blk[0], B = r->blk[1], C = r->blk[2], D = r->blk[3];
	if (!r->blk_good[1]) return;
	r->groups++;
	if (r->blk_good[0]) { r->pi = A; r->has_pi = 1; }
	int type = B >> 12, ver = (B >> 11) & 1;
	r->tp = (B >> 10) & 1;
	r->pty = (B >> 5) & 31;
	if (type == 0) {
		r->ta = (B >> 4) & 1;
		r->ms = (B >> 3) & 1;
		if (!r->blk_good[3]) return;
		int seg = B & 3;
		uint8_t c1 = D >> 8, c2 = D & 0xff;
		if (r->ps[seg * 2] != c1 || r->ps[seg * 2 + 1] != c2) {
			/* changed text: restart collection */
			if (r->ps_mask == 0xf) r->ps_mask = 0;
		}
		r->ps[seg * 2] = c1;
		r->ps[seg * 2 + 1] = c2;
		r->ps_mask |= 1 << seg;
		if (r->ps_mask == 0xf) {
			memcpy(r->ps_full, r->ps, 8);
			r->ps_valid = 1;
		}
		if (ver == 0 && r->blk_good[2]) { rds_add_af(r, C >> 8); rds_add_af(r, C & 0xff); }
	} else if (type == 2) {
		int ab = (B >> 4) & 1, seg = B & 15;
		if (ab != r->rt_ab) { memset(r->rt, ' ', sizeof r->rt); r->rt_mask = 0; r->rt_ab = ab; r->rt_len = 0; }
		if (ver == 0) {
			if (!r->blk_good[2] || !r->blk_good[3]) return;
			uint8_t ch[4] = {C >> 8, C & 0xff, D >> 8, D & 0xff};
			for (int i = 0; i < 4; i++) {
				int p = seg * 4 + i;
				if (ch[i] == 0x0d) { if (r->rt_len == 0 || p < r->rt_len) r->rt_len = p; }
				r->rt[p] = ch[i];
			}
		} else {
			if (!r->blk_good[3]) return;
			r->rt[seg * 2] = D >> 8;
			r->rt[seg * 2 + 1] = D & 0xff;
			if ((D >> 8) == 0x0d) r->rt_len = seg * 2;
			else if ((D & 0xff) == 0x0d) r->rt_len = seg * 2 + 1;
		}
		r->rt_mask |= 1 << seg;
	} else if (type == 4 && ver == 0 && r->blk_good[2] && r->blk_good[3]) {
		int mjd = ((B & 3) << 15) | (C >> 1);
		int y = (int)((mjd - 15078.2) / 365.25);
		int m = (int)((mjd - 14956.1 - (int)(y * 365.25)) / 30.6001);
		int d = mjd - 14956 - (int)(y * 365.25) - (int)(m * 30.6001);
		int k = (m == 14 || m == 15) ? 1 : 0;
		r->ct_y = 1900 + y + k;
		r->ct_mo = m - 1 - k * 12;
		r->ct_d = d;
		r->ct_h = ((C & 1) << 4) | (D >> 12);
		r->ct_mi = (D >> 6) & 63;
		r->ct_off = ((D >> 5) & 1) ? -(D & 31) : (D & 31);
		if (r->ct_h < 24 && r->ct_mi < 60 && r->ct_mo >= 1 && r->ct_mo <= 12) r->has_ct = 1;
	}
}

static void rds_bit(rds_t *r, int bit)
{
	r->reg = ((r->reg << 1) | (unsigned)bit) & 0x3FFFFFF;
	r->bits++;
	if (!r->synced) {
		uint16_t s = rds_syndrome(r->reg);
		int t = -1;
		for (int i = 0; i < 5; i++) if (s == rds_offset[i]) { t = i == 4 ? 2 : i; break; }
		if (t >= 0) {
			if (r->last_hit_type >= 0 && r->bits - r->last_hit_bits == 26 && t == (r->last_hit_type + 1) % 4) {
				r->synced = 1;
				r->expect = (t + 1) % 4;
				r->bad_run = 0;
				memset(r->blk_good, 0, sizeof r->blk_good);
				r->blk[t] = r->reg >> 10;
				r->blk_good[t] = 1;
				r->last_hit_bits = r->bits;
				return;
			}
			r->last_hit_type = t;
			r->last_hit_bits = r->bits;
		}
		return;
	}
	if (r->bits - r->last_hit_bits < 26) return;
	r->last_hit_bits = r->bits;
	uint16_t s = rds_syndrome(r->reg);
	int e = r->expect;
	int ok = s == rds_offset[e] || (e == 2 && s == rds_offset[4]);
	r->blk[e] = r->reg >> 10;
	r->blk_good[e] = ok;
	if (ok) r->bad_run = 0;
	else { r->bad_blocks++; if (++r->bad_run > 12) { r->synced = 0; r->last_hit_type = -1; return; } }
	if (e == 3) {
		rds_group(r);
		memset(r->blk_good, 0, sizeof r->blk_good);
	}
	r->expect = (e + 1) % 4;
}

/* one MPX sample at 240 kHz */
static inline void rds_sample(rds_t *r, float mpx)
{
	cf bb = mpx * ((float)cos(r->nco) - (float)sin(r->nco) * I);
	r->nco += r->nco_step;
	if (r->nco > 2 * M_PI) r->nco -= 2 * M_PI;
	cf y;
	if (!firc_push(&r->lp, bb, &y)) return;
	/* Costas loop (BPSK) */
	cf rr = y * ((float)cos(r->cphase) - (float)sin(r->cphase) * I);
	float mag = cabsf(rr) + 1e-9f;
	float e = (crealf(rr) > 0 ? 1.0f : -1.0f) * cimagf(rr) / mag;
	r->cfreq += 0.00004 * e;
	if (r->cfreq > 0.02) r->cfreq = 0.02;
	if (r->cfreq < -0.02) r->cfreq = -0.02;
	r->cphase += r->cfreq + 0.02 * e;
	if (r->cphase > M_PI) r->cphase -= 2 * M_PI;
	if (r->cphase < -M_PI) r->cphase += 2 * M_PI;
	float v = crealf(rr);
	r->hist[r->hpos & 63] = v;
	r->hpos++;
	r->bitpos += 1.0;
	if (r->bitpos < r->T + 1.0) return;
	r->bitpos -= r->T;
	/* bit ended one sample ago; evaluate manchester halves with early/on-time/late timing */
	double T = r->T;
	float val[3];
	for (int o = 0; o < 3; o++) {
		int end = r->hpos - o; /* exclusive */
		int half = (int)lround(T / 2);
		int full = (int)lround(T);
		float a = 0, b = 0;
		for (int k = 0; k < half; k++) b += r->hist[(end - 1 - k) & 63];
		for (int k = half; k < full; k++) a += r->hist[(end - 1 - k) & 63];
		val[o] = a - b;
	}
	/* val[0] = late (boundary at newest sample), val[1] on time, val[2] early */
	float err = fabsf(val[0]) - fabsf(val[2]);
	float norm = fabsf(val[1]) + 1e-6f;
	double adj = 0.25 * err / norm;
	if (adj > 0.5) adj = 0.5;
	if (adj < -0.5) adj = -0.5;
	r->bitpos -= adj;
	int b = val[1] > 0 ? 1 : 0;
	int data = b ^ r->prev_bit;
	r->prev_bit = b;
	rds_bit(r, data);
}

/* ---------------- receiver ---------------- */

struct sdr_ctx {
	rtlsdr_dev_t *dev;
	pthread_t thr;
	volatile int running, alive, sweeping, stop_req;
	pthread_mutex_t lk, usb_lk;

	uint32_t freq;
	int off;                 /* signal offset inside the IQ band */
	int mode, bw;
	volatile float volume;
	volatile int muted;
	double squelch;
	int stereo_on, deemph_us;
	volatile int reconfig;

	/* dsp */
	double nco, nco_step;
	firc d1, d2, d3, ch;     /* 1.92M->480k, 480k->240k, 240k->48k, 48k channel */
	cf last2;
	firr mono, stereo;
	double pll_p, pll_w, pilot_i;
	double de_l, de_r, de_a;
	rds_t rds;
	cf last48;
	double am_dc, am_car, agc;
	double ssb_ph;
	firc ssb;
	double pwr_acc; int pwr_n;
	double level_db, snr_db, noise_db;
	int overload, ovl_count;
	float sq_gate;

	/* DSP extras */
	int nr_level;            /* 0 off .. 3 high */
	int nb_on, sam_on, adaptive_fm;
	/* AM extras: auto notch (NLMS line enhancer), SAM lock detector + sideband select */
	int anf_on, am_sb;                 /* am_sb: 0 both, 1 upper, 2 lower (SAM only) */
	float anf_w[256], anf_h[512];
	int anf_pos;
	double sam_lock;
	float hil_q[2 * 255], hil_i[2 * 255];   /* phasing sideband selector (Hilbert on Q, delayed I) */
	int hil_pos;
	int fm_bw_req;           /* 0 = auto */
	int fm_bw_cur;
	int bw_settle;           /* spectrum updates to wait after tuning before adapting */
	firc wch;                /* WFM channel filter at 240k */
	/* TEF-style FM extras */
	int eq_on, ims_on, softmute_on;
#define CMA_N 32
#define CMA_CENTER (CMA_N - 5)   /* main path near the newest tap: 4 taps for pre-echoes, 27 (113 µs) for later echoes */
	cf cma_w[CMA_N], cma_x[CMA_N * 2];
	int cma_pos, cma_active;
	double cma_pw, cma_jin, cma_jout, cma_hz[8];
	cf cma_last_byp;
	double env_m1, env_m2, mp;   /* envelope mean / mean square, multipath 0..1 */
	double usn_z[4], usn_p, mpx_p, mpx_dc, sm_g;
	double blend, hc_l, hc_r, hc_a;
	double nb_avg; int nb_hold;
	double sam_ph, sam_w, sam_car, sam_dc;
	/* noise reduction STFT */
	float nr_in[512], nr_out[1024], nr_noise[257], nr_psd[257], nr_gain[257];
	int nr_pos, nr_init;

	/* digital decoders */
	int dev_fs;              /* device sample rate currently applied (FS for analog modes) */
	struct adsb *adsb;
	struct digital *dig;
	sdr_item itemq[256];
	int iq_rd, iq_wr, iq_fill;
	pthread_mutex_t iq_lk;

	/* spectrum */
	cf specbuf[SPEC_N];
	int spec_fill, spec_skip;
	float spec_db[SPEC_N];
	int spec_valid;

	/* audio */
	float *aud;
	int a_rd, a_wr, a_fill;
	pthread_mutex_t a_lk;
#ifdef _WIN32
	HWAVEOUT wo;
	WAVEHDR wh[6];
	float *wbuf[6];
	HANDLE wev;
	pthread_t wthr;
#elif defined(__ANDROID__)
	AAudioStream *as;
#else
	AudioComponentInstance au;
#endif
	int au_on;
	FILE *wav;
	uint32_t wav_bytes;
	volatile int tap_fd;
	int16_t tap_buf[960 * 2];
	int tap_n, tap_off;
	float tetra_prev, tetra_phase;   /* TETRA voice 8k -> 48k resampler state */
};

static float lut[256];

/* ---------------- decoded-item queue (digital decoders) ---------------- */

#define ITEMQ_N 256

static void item_push(sdr_ctx *c, const sdr_item *it)
{
	pthread_mutex_lock(&c->iq_lk);
	c->itemq[c->iq_wr] = *it;
	c->iq_wr = (c->iq_wr + 1) % ITEMQ_N;
	if (c->iq_fill < ITEMQ_N) c->iq_fill++;
	else c->iq_rd = (c->iq_rd + 1) % ITEMQ_N;   /* queue full: drop the oldest */
	pthread_mutex_unlock(&c->iq_lk);
}

static void adsb_emit_cb(void *user, const sdr_item *it) { item_push((sdr_ctx *)user, it); }

/* device sample rate a mode needs */
static int mode_fs(int mode) { return mode == SDR_ADSB ? ADSB_FS : FS; }

/* narrowband digital decoders that consume the 240 kHz stage-2 stream */
static int mode_is_narrow_digital(int mode)
{
	return mode == SDR_AIS || mode == SDR_POCSAG || mode == SDR_ACARS || mode == SDR_APRS || mode == SDR_ISM || mode == SDR_TETRA || mode == SDR_LRPT;
}

static void audio_push(sdr_ctx *c, float l, float r)
{
	if (c->tap_fd >= 0) {
		/* finish a block that was only partly written (keeps L/R and sample alignment) */
		if (c->tap_off > 0) {
			ssize_t w = write(c->tap_fd, (char *)c->tap_buf + c->tap_off, sizeof c->tap_buf - (size_t)c->tap_off);
			if (w > 0) c->tap_off += (int)w;
			if (c->tap_off >= (int)sizeof c->tap_buf) { c->tap_off = 0; c->tap_n = 0; }
		}
		if (c->tap_off == 0) {
			c->tap_buf[c->tap_n * 2] = (int16_t)fmaxf(-32767, fminf(32767, l * 32767));
			c->tap_buf[c->tap_n * 2 + 1] = (int16_t)fmaxf(-32767, fminf(32767, r * 32767));
			if (++c->tap_n == 960) {
				ssize_t w = write(c->tap_fd, c->tap_buf, sizeof c->tap_buf);
				if (w > 0 && w < (ssize_t)sizeof c->tap_buf) c->tap_off = (int)w;   /* rest goes out next time */
				else c->tap_n = 0;                                                  /* written, or dropped when the encoder is behind */
			}
		}
	}
	pthread_mutex_lock(&c->a_lk);
	if (c->a_fill < AUD_FRAMES) {
		c->aud[c->a_wr * 2] = l;
		c->aud[c->a_wr * 2 + 1] = r;
		c->a_wr = (c->a_wr + 1) % AUD_FRAMES;
		c->a_fill++;
	}
	pthread_mutex_unlock(&c->a_lk);
	if (c->wav) {
		short s[2];
		float g = 1.0f;
		s[0] = (short)fmaxf(-32767, fminf(32767, l * g * 32767));
		s[1] = (short)fmaxf(-32767, fminf(32767, r * g * 32767));
		fwrite(s, 2, 2, c->wav);
		c->wav_bytes += 4;
	}
}

/* TETRA TCH/S decoded voice (mono int16 @ rate, typically 8 kHz) -> resample to AR and play */
static void sdr_tetra_audio(void *user, const int16_t *pcm, int n, int rate)
{
	sdr_ctx *c = user;
	if (rate <= 0) return;
	float step = (float)rate / (float)AR;   /* input samples advanced per output sample */
	for (int i = 0; i < n; i++) {
		float cur = pcm[i] * (1.0f / 32768.0f);
		while (c->tetra_phase < 1.0f) {
			float s = c->tetra_prev + (cur - c->tetra_prev) * c->tetra_phase;
			audio_push(c, s, s);
			c->tetra_phase += step;
		}
		c->tetra_phase -= 1.0f;
		c->tetra_prev = cur;
	}
}

static void audio_fill(sdr_ctx *c, float *out, unsigned frames)
{
	float v = c->muted ? 0 : c->volume;
	unsigned got = 0;
	pthread_mutex_lock(&c->a_lk);
	/* keep latency bounded */
	while (c->a_fill > AR / 2) { c->a_rd = (c->a_rd + 1) % AUD_FRAMES; c->a_fill--; }
	while (got < frames && c->a_fill > 0) {
		out[got * 2] = c->aud[c->a_rd * 2] * v;
		out[got * 2 + 1] = c->aud[c->a_rd * 2 + 1] * v;
		c->a_rd = (c->a_rd + 1) % AUD_FRAMES;
		c->a_fill--;
		got++;
	}
	pthread_mutex_unlock(&c->a_lk);
	for (; got < frames; got++) out[got * 2] = out[got * 2 + 1] = 0;
}

#ifdef _WIN32
static void *wo_main(void *a)
{
	sdr_ctx *c = a;
	while (c->au_on) {
		for (int i = 0; i < 6; i++) {
			WAVEHDR *h = &c->wh[i];
			if (h->dwUser == 0 || (h->dwFlags & WHDR_DONE)) {
				audio_fill(c, c->wbuf[i], 960);
				h->dwFlags &= ~WHDR_DONE;
				h->dwUser = 1;
				waveOutWrite(c->wo, h, sizeof(WAVEHDR));
			}
		}
		WaitForSingleObject(c->wev, 30);
	}
	return NULL;
}

static void audio_open(sdr_ctx *c)
{
	WAVEFORMATEX f = {0};
	f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT; f.nChannels = 2; f.nSamplesPerSec = AR;
	f.wBitsPerSample = 32; f.nBlockAlign = 8; f.nAvgBytesPerSec = AR * 8;
	c->wev = CreateEvent(NULL, FALSE, FALSE, NULL);
	if (waveOutOpen(&c->wo, WAVE_MAPPER, &f, (DWORD_PTR)c->wev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) return;
	for (int i = 0; i < 6; i++) {
		c->wbuf[i] = calloc(960 * 2, sizeof(float));
		memset(&c->wh[i], 0, sizeof(WAVEHDR));
		c->wh[i].lpData = (LPSTR)c->wbuf[i];
		c->wh[i].dwBufferLength = 960 * 8;
		waveOutPrepareHeader(c->wo, &c->wh[i], sizeof(WAVEHDR));
	}
	c->au_on = 1;
	pthread_create(&c->wthr, NULL, wo_main, c);
}

static void audio_close(sdr_ctx *c)
{
	if (!c->au_on) return;
	c->au_on = 0;
	SetEvent(c->wev);
	pthread_join(c->wthr, NULL);
	waveOutReset(c->wo);
	for (int i = 0; i < 6; i++) { waveOutUnprepareHeader(c->wo, &c->wh[i], sizeof(WAVEHDR)); free(c->wbuf[i]); }
	waveOutClose(c->wo);
	CloseHandle(c->wev);
}
#elif defined(__ANDROID__)
static aaudio_data_callback_result_t aa_cb(AAudioStream *s, void *user, void *data, int32_t frames)
{
	(void)s;
	audio_fill(user, data, (unsigned)frames);
	return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void audio_open(sdr_ctx *c)
{
	AAudioStreamBuilder *b;
	if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
	AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
	AAudioStreamBuilder_setChannelCount(b, 2);
	AAudioStreamBuilder_setSampleRate(b, AR);
	/* usage defaults to media, so the volume keys and TalkBack ducking behave like a music player */
	AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
	AAudioStreamBuilder_setDataCallback(b, aa_cb, c);
	aaudio_result_t r = AAudioStreamBuilder_openStream(b, &c->as);
	AAudioStreamBuilder_delete(b);
	if (r != AAUDIO_OK) { c->as = NULL; return; }
	AAudioStream_requestStart(c->as);
	c->au_on = 1;
}

static void audio_close(sdr_ctx *c)
{
	if (!c->au_on) return;
	AAudioStream_requestStop(c->as);
	AAudioStream_close(c->as);
	c->as = NULL;
	c->au_on = 0;
}
#else
static OSStatus au_render(void *ref, AudioUnitRenderActionFlags *f, const AudioTimeStamp *t, UInt32 b, UInt32 n, AudioBufferList *io)
{
	(void)f; (void)t; (void)b;
	audio_fill(ref, io->mBuffers[0].mData, n);
	return noErr;
}

static void audio_open(sdr_ctx *c)
{
	AudioComponentDescription d = {0};
	d.componentType = kAudioUnitType_Output;
	d.componentSubType = kAudioUnitSubType_DefaultOutput;
	d.componentManufacturer = kAudioUnitManufacturer_Apple;
	AudioComponent comp = AudioComponentFindNext(NULL, &d);
	if (!comp || AudioComponentInstanceNew(comp, &c->au) != noErr) return;
	AudioStreamBasicDescription f = {0};
	f.mSampleRate = AR; f.mFormatID = kAudioFormatLinearPCM;
	f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
	f.mChannelsPerFrame = 2; f.mBitsPerChannel = 32; f.mBytesPerFrame = 8; f.mFramesPerPacket = 1; f.mBytesPerPacket = 8;
	AudioUnitSetProperty(c->au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
	AURenderCallbackStruct cb = {au_render, c};
	AudioUnitSetProperty(c->au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
	if (AudioUnitInitialize(c->au) != noErr) { AudioComponentInstanceDispose(c->au); c->au = NULL; return; }
	AudioOutputUnitStart(c->au);
	c->au_on = 1;
}

static void audio_close(sdr_ctx *c)
{
	if (!c->au_on) return;
	AudioOutputUnitStop(c->au);
	AudioUnitUninitialize(c->au);
	AudioComponentInstanceDispose(c->au);
	c->au = NULL;
	c->au_on = 0;
}
#endif

static int default_bw(int mode)
{
	switch (mode) {
	case SDR_WFM: return 200000;
	case SDR_NFM: return 12500;
	case SDR_AM: return 9000;
	case SDR_USB: case SDR_LSB: return 2700;
	case SDR_CW: return 500;
	}
	return 10000;
}

static void hil_design(void);

/* (re)build filters for the current mode; called with lk held */
static void configure(sdr_ctx *c)
{
	if (c->mode == SDR_ADSB) {
		/* magnitude (PPM) demod: offset-invariant, so just keep the signal off DC */
		c->off = OFFSET;
		if (!c->adsb) c->adsb = adsb_new();
		if (c->dig) { dig_free(c->dig); c->dig = NULL; }
		c->spec_valid = 0;
		c->reconfig = 0;
		return;
	}
	c->off = c->freq < 1500000 ? -OFFSET : OFFSET;
	c->nco_step = -2 * M_PI * (double)c->off / FS;
	firc_init(&c->d1, 48, 4, 150000.0 / FS);
	firc_init(&c->d2, 80, 2, 105000.0 / 480000.0);
	if (mode_is_narrow_digital(c->mode)) {
		if (c->dig) dig_free(c->dig);     /* rebuild for this mode/freq (resets decoder state) */
		c->dig = dig_new(c->mode, c->freq);
		c->tetra_prev = 0; c->tetra_phase = 0;
		if (c->dig) dig_set_audio_cb(c->dig, sdr_tetra_audio, c);   /* TETRA clear voice -> speaker */
		c->spec_valid = 0;
		c->reconfig = 0;
		return;
	}
	if (c->dig) { dig_free(c->dig); c->dig = NULL; }   /* leaving a digital mode */
	if (c->mode == SDR_WFM) {
		firr_init(&c->mono, 96, 5, 15000.0 / FS2);
		firr_init(&c->stereo, 96, 5, 15000.0 / FS2);
		firc_init(&c->rds.lp, 481, 10, 2000.0 / FS2);
		rds_reset(&c->rds);
		c->rds.last_hit_type = -1;
		c->pll_p = 0;
		c->pll_w = 2 * M_PI * 19000.0 / FS2;
		c->fm_bw_req = c->bw >= 190000 && c->adaptive_fm ? 0 : c->bw;
		c->fm_bw_cur = c->fm_bw_req ? c->fm_bw_req : 236000;
		firc_init(&c->wch, c->fm_bw_cur < 120000 ? 97 : 65, 1, (c->fm_bw_cur / 2.0) / FS2);
		c->blend = 1;
		memset(c->cma_w, 0, sizeof c->cma_w);
		memset(c->cma_x, 0, sizeof c->cma_x);
		c->cma_w[CMA_CENTER] = 1;
		c->cma_pos = 0; c->cma_pw = 0; c->cma_jin = 0; c->cma_jout = 0; c->cma_active = 0;
		memset(c->cma_hz, 0, sizeof c->cma_hz); c->cma_last_byp = 0;
		c->env_m1 = c->env_m2 = c->mp = 0;
		memset(c->usn_z, 0, sizeof c->usn_z);
		c->usn_p = c->mpx_p = c->mpx_dc = 0;
		c->sm_g = 1;
		c->pilot_i = 0;
		double tau = c->deemph_us > 0 ? c->deemph_us * 1e-6 : 0;
		c->de_a = tau > 0 ? 1 - exp(-1.0 / (AR * tau)) : 1;
	} else {
		double half = c->bw / 2.0;
		firc_init(&c->d3, 64, 5, fmax(half + 4000, 8000) / FS2);
		if (c->mode == SDR_USB || c->mode == SDR_LSB) firc_init(&c->ch, 129, 1, (c->bw - 300) / 2.0 / AR);
		else if (c->mode == SDR_CW) firc_init(&c->ch, 191, 1, half / AR);
		else firc_init(&c->ch, 129, 1, half / AR);
		c->am_dc = 0; c->am_car = 0; c->agc = 0.01;
		c->sam_ph = 0; c->sam_w = 0; c->sam_car = 0; c->sam_dc = 0; c->sam_lock = 0;
		hil_design();
		memset(c->hil_q, 0, sizeof c->hil_q); memset(c->hil_i, 0, sizeof c->hil_i); c->hil_pos = 0;
		memset(c->anf_w, 0, sizeof c->anf_w); memset(c->anf_h, 0, sizeof c->anf_h); c->anf_pos = 0;
		c->nr_init = 0; c->nr_pos = 0;
		memset(c->nr_out, 0, sizeof c->nr_out);
	}
	c->spec_valid = 0;
	c->reconfig = 0;
}

static void wfm_set_bw(sdr_ctx *c, int bw)
{
	if (bw == c->fm_bw_cur) return;
	c->fm_bw_cur = bw;
	firc_init(&c->wch, bw < 120000 ? 97 : 65, 1, (bw / 2.0) / FS2);
}

static float cma_mu = 0.00005f;

/* Constant-modulus equalizer: an FM carrier has a constant envelope, so any amplitude ripple is multipath.
   A short adaptive FIR (12 taps = 50 µs at 240 kS/s) learns the inverse of the echo channel. */
static cf cma_eq(sdr_ctx *c, cf x, cf *bypass)
{
	*bypass = x;
	double p = crealf(x * conjf(x));
	c->cma_pw += (p - c->cma_pw) * 0.0005;
	if (c->cma_pw < 1e-12) return x;
	cf xn = x / (float)sqrt(c->cma_pw);
	c->cma_x[c->cma_pos] = xn;
	c->cma_x[c->cma_pos + CMA_N] = xn;
	const cf *b = c->cma_x + c->cma_pos + 1;   /* oldest .. newest */
	c->cma_pos = (c->cma_pos + 1) % CMA_N;
	cf y = 0;
	for (int k = 0; k < CMA_N; k++) y += c->cma_w[k] * b[k];
	float e = crealf(y * conjf(y)) - 1.0f;
	const float mu = cma_mu;
	cf g = mu * e * y;
	for (int k = 0; k < CMA_N; k++) c->cma_w[k] -= g * conjf(b[k]);
	if (!isfinite(crealf(c->cma_w[0])) || cabsf(c->cma_w[CMA_CENTER]) > 8) {   /* diverged: start again */
		memset(c->cma_w, 0, sizeof c->cma_w);
		c->cma_w[CMA_CENTER] = 1;
		return x;
	}
	/* the equalizer output is delayed by (CMA_N-1-CMA_CENTER) samples; keep the bypass path aligned */
	*bypass = b[CMA_CENTER];   /* input delayed like the equalizer output */
	return y;
}

/* 2nd-order Butterworth high-pass (RBJ), state z[2] */
static float hp70(double *z, float x)
{
	static int init; static double b0, b1, b2, a1, a2;
	if (!init) {
		double w0 = 2 * M_PI * 70000.0 / FS2, cs = cos(w0), al = sin(w0) / (2 * 0.7071);
		double a0 = 1 + al;
		b0 = (1 + cs) / 2 / a0; b1 = -(1 + cs) / a0; b2 = b0; a1 = -2 * cs / a0; a2 = (1 - al) / a0;
		init = 1;
	}
	double y = b0 * x + z[0];
	z[0] = b1 * x - a1 * y + z[1];
	z[1] = b2 * x - a2 * y;
	return (float)y;
}

static void demod_wfm(sdr_ctx *c, cf z0)
{
	cf z;
	if (c->fm_bw_cur < 230000) firc_push(&c->wch, z0, &z); else z = z0;
	/* multipath indicator: amplitude fluctuation of the carrier (~20 ms window) */
	{
		double a = cabsf(z);
		c->env_m1 += (a - c->env_m1) * 0.0002;
		c->env_m2 += (a * a - c->env_m2) * 0.0002;
		double v = c->env_m2 - c->env_m1 * c->env_m1;
		double mp = c->env_m1 > 1e-9 && v > 0 ? sqrt(v) / c->env_m1 : 0;
		c->mp += (mp - c->mp) * 0.00005;
	}
	float mpx;
	if (c->eq_on) {
		/* decode both the equalized and the plain path; keep the one with less noise above 70 kHz in the MPX
		   (a clean FM signal has nothing there), so the equalizer can never make reception worse */
		cf byp, y = cma_eq(c, z, &byp);
		float m_eq = cargf(y * conjf(c->last2)) * (float)(FS2 / (2 * M_PI * 75000.0));
		float m_by = cargf(byp * conjf(c->cma_last_byp)) * (float)(FS2 / (2 * M_PI * 75000.0));
		c->last2 = y; c->cma_last_byp = byp;
		float he = hp70(c->cma_hz, hp70(c->cma_hz + 2, m_eq)), hb = hp70(c->cma_hz + 4, hp70(c->cma_hz + 6, m_by));
		c->cma_jout += (he * he - c->cma_jout) * 0.0001;
		c->cma_jin += (hb * hb - c->cma_jin) * 0.0001;
		if (c->cma_active ? c->cma_jout > c->cma_jin * 1.0 : c->cma_jout < c->cma_jin * 0.95) c->cma_active = !c->cma_active;
		mpx = c->cma_active ? m_eq : m_by;
	} else {
		cf p = z * conjf(c->last2);
		c->last2 = z;
		mpx = cargf(p) * (float)(FS2 / (2 * M_PI * 75000.0));
	}
	{
		static FILE *dump; static int checked;
		if (!checked) { checked = 1; const char *d = getenv("SDR_DUMP_MPX"); if (d) dump = fopen(d, "wb"); }
		if (dump) fwrite(&mpx, 4, 1, dump);
	}
	/* pilot PLL */
	double s = sin(c->pll_p), co = cos(c->pll_p);
	double err = mpx * -s;
	c->pilot_i += (mpx * co - c->pilot_i) * 0.0005;
	c->pll_w += 0.0000008 * err;
	double wmin = 2 * M_PI * 18990.0 / FS2, wmax = 2 * M_PI * 19010.0 / FS2;
	if (c->pll_w < wmin) c->pll_w = wmin;
	if (c->pll_w > wmax) c->pll_w = wmax;
	c->pll_p += c->pll_w + 0.003 * err;
	if (c->pll_p > 2 * M_PI) c->pll_p -= 2 * M_PI;
	float dsb = mpx * (float)(-2 * sin(2 * c->pll_p));
	rds_sample(&c->rds, mpx);
	/* USN (noise above 70 kHz in the MPX) and carrier offset */
	{
		float h = hp70(c->usn_z + 2, hp70(c->usn_z, mpx));
		c->usn_p += (h * h - c->usn_p) * 0.0002;
		c->mpx_p += (mpx * mpx - c->mpx_p) * 0.0002;
		c->mpx_dc += (mpx - c->mpx_dc) * 0.00002;
	}
	float m, sd;
	int got = firr_push(&c->mono, mpx, &m);
	int got2 = firr_push(&c->stereo, dsb, &sd);
	if (!got || !got2) return;
	int stereo = c->stereo_on && fabs(c->pilot_i) > 0.015;
	/* effective quality: with iMS, multipath counts as lost signal-to-noise */
	double q = c->snr_db - (c->ims_on ? c->mp * 100 * 0.8 : 0);
	int adapt = c->adaptive_fm || c->ims_on;
	/* stereo blend: full stereo above 32 dB, mono below 20 dB */
	double target = stereo ? (adapt ? fmin(1, fmax(0, (q - 20) / 12)) : 1) : 0;
	c->blend += (target - c->blend) * 0.0005;
	float k = (float)c->blend;
	float l = m + k * sd, r = m - k * sd;
	c->de_l += (l - c->de_l) * c->de_a;
	c->de_r += (r - c->de_r) * c->de_a;
	/* adaptive high-cut: no cut above 35 dB, down to 3 kHz at 12 dB */
	float ol = (float)c->de_l, orr = (float)c->de_r;
	if (adapt && q < 35) {
		double fc = 3000 + (15000 - 3000) * fmin(1, fmax(0, (q - 12) / 23));
		double a = 1 - exp(-2 * M_PI * fc / AR);
		c->hc_a += (a - c->hc_a) * 0.001;
		c->hc_l += (ol - c->hc_l) * c->hc_a;
		c->hc_r += (orr - c->hc_r) * c->hc_a;
		ol = (float)c->hc_l; orr = (float)c->hc_r;
	} else {
		c->hc_l = ol; c->hc_r = orr; c->hc_a = 1;
	}
	/* soft mute: up to -20 dB below 16 dB quality */
	double smt = c->softmute_on ? fmin(1, fmax(0.1, (c->snr_db - 4) / 12)) : 1;
	c->sm_g += (smt - c->sm_g) * 0.0005;
	float g = 0.45f * (float)c->sm_g;
	audio_push(c, ol * g, orr * g);
}

/* STFT spectral subtraction, 512-point frames, hop 256, sqrt-Hann windows. Returns delayed sample. */
static float nr_process(sdr_ctx *c, float x)
{
	static float win[512];
	static int win_init;
	if (!win_init) { for (int i = 0; i < 512; i++) win[i] = sqrtf(0.5f - 0.5f * cosf(2 * (float)M_PI * i / 512)); win_init = 1; }
	c->nr_in[c->nr_pos + 256] = x;
	float y = c->nr_out[c->nr_pos];
	c->nr_pos++;
	if (c->nr_pos < 256) return y;
	/* frame complete: nr_in holds 512 samples (previous 256 + new 256) */
	cf X[512];
	for (int i = 0; i < 512; i++) X[i] = c->nr_in[i] * win[i];
	fft(X, 512);
	static const float beta_t[4] = {0, 1.2f, 1.8f, 2.6f}, floor_t[4] = {1, 0.2f, 0.12f, 0.07f};
	float beta = beta_t[c->nr_level], gfloor = floor_t[c->nr_level];
	for (int k = 0; k <= 256; k++) {
		float p = crealf(X[k] * conjf(X[k])) + 1e-12f;
		if (!c->nr_init) { c->nr_psd[k] = p; c->nr_noise[k] = p; c->nr_gain[k] = 1; }
		c->nr_psd[k] = 0.7f * c->nr_psd[k] + 0.3f * p;
		/* minimum tracking with slow rise */
		if (c->nr_psd[k] < c->nr_noise[k]) c->nr_noise[k] = c->nr_psd[k];
		else c->nr_noise[k] *= 1.004f;
		float g = 1 - beta * c->nr_noise[k] / c->nr_psd[k];
		if (g < gfloor) g = gfloor;
		c->nr_gain[k] = 0.5f * c->nr_gain[k] + 0.5f * g;
	}
	c->nr_init = 1;
	for (int k = 0; k <= 256; k++) { X[k] *= c->nr_gain[k]; if (k > 0 && k < 256) X[512 - k] *= c->nr_gain[k]; }
	/* inverse FFT via conjugate trick */
	for (int i = 0; i < 512; i++) X[i] = conjf(X[i]);
	fft(X, 512);
	/* overlap-add: shift output buffer by 256, add new frame */
	memmove(c->nr_out, c->nr_out + 256, 256 * sizeof(float));
	memset(c->nr_out + 256, 0, 768 * sizeof(float));
	for (int i = 0; i < 512; i++) c->nr_out[i] += crealf(X[i]) / 512 * win[i];
	memmove(c->nr_in, c->nr_in + 256, 256 * sizeof(float));
	c->nr_pos = 0;
	return y;
}

/* Automatic notch: an NLMS predictor fed with the signal delayed by 0.5 ms learns whatever is
   periodic (heterodyne whistles, carriers of other stations) and subtracts it; speech changes too
   fast to be predicted, so it passes. */
#ifndef ANF_N
#define ANF_N 128
#endif
#ifndef ANF_D
#define ANF_D 192
#endif
#ifndef ANF_MU
#define ANF_MU 0.0005f
#endif
#define ANF_L 512
static float anf_process(sdr_ctx *c, float x)
{
	c->anf_h[c->anf_pos] = x;
	float y = 0, pw = 1e-6f;
	int p = c->anf_pos - ANF_D;
	for (int k = 0; k < ANF_N; k++) {
		float r = c->anf_h[(p - k) & (ANF_L - 1)];
		y += c->anf_w[k] * r;
		pw += r * r;
	}
	float e = x - y;
	float mu = ANF_MU / pw;
	for (int k = 0; k < ANF_N; k++) {
		float r = c->anf_h[(p - k) & (ANF_L - 1)];
		c->anf_w[k] = c->anf_w[k] * 0.99999f + mu * e * r;
	}
	c->anf_pos = (c->anf_pos + 1) & (ANF_L - 1);
	return e;
}

/* Hilbert transformer (255 taps, Blackman) for the SAM sideband selector */
#define HIL_N 255
static float hil_h[HIL_N];
static void hil_design(void)
{
	if (hil_h[0] != 0) return;
	for (int i = 0; i < HIL_N; i++) {
		int k = i - (HIL_N - 1) / 2;
		double w = 0.42 - 0.5 * cos(2 * M_PI * i / (HIL_N - 1)) + 0.08 * cos(4 * M_PI * i / (HIL_N - 1));
		hil_h[i] = (k & 1) ? (float)(2.0 / (M_PI * k) * w) : 0.0f;
	}
}

/* Phasing-method sideband selection on the carrier-locked baseband: usb = I - H{Q}, lsb = I + H{Q}.
   A locked DSB signal has Q ~ 0, so the wanted audio passes untouched; interference on one side
   shows up in Q and is cancelled on that side. */
static float sideband_select(sdr_ctx *c, cf rot, int sb)
{
	float q = cimagf(rot), i = crealf(rot);
	c->hil_q[c->hil_pos] = q; c->hil_q[c->hil_pos + HIL_N] = q;
	c->hil_i[c->hil_pos] = i; c->hil_i[c->hil_pos + HIL_N] = i;
	if (++c->hil_pos == HIL_N) c->hil_pos = 0;
	const float *bq = c->hil_q + c->hil_pos;          /* oldest .. newest */
	float hq = 0;
	for (int k = 0; k < HIL_N; k += 2) hq += hil_h[k] * bq[HIL_N - 1 - k];   /* taps are non-zero at even indices (centre 127 is odd) */
	float id = c->hil_i[c->hil_pos + (HIL_N - 1) / 2];
	return sb == 1 ? id - hq : id + hq;
}

static void demod_narrow(sdr_ctx *c, cf z)
{
	/* noise blanker on the 240 kHz stream: blank impulses far above the average level */
	if (c->nb_on) {
		float a = cabsf(z);
		if (c->nb_avg > 0 && a > 8 * c->nb_avg) c->nb_hold = 24;
		c->nb_avg += (a - c->nb_avg) * 0.0002;
		if (c->nb_hold > 0) { c->nb_hold--; z = 0; }
	}
	cf y;
	if (!firc_push(&c->d3, z, &y)) return;
	cf w;
	float out = 0;
	if (c->mode == SDR_USB || c->mode == SDR_LSB || c->mode == SDR_CW) {
		double shift = c->mode == SDR_USB ? 1650 : c->mode == SDR_LSB ? -1650 : 700;
		cf rot = (float)cos(c->ssb_ph) + (float)sin(c->ssb_ph) * I;
		firc_push(&c->ch, y * conjf(rot), &w);
		cf back = w * rot;
		c->ssb_ph += 2 * M_PI * shift / AR;
		if (c->ssb_ph > 2 * M_PI) c->ssb_ph -= 2 * M_PI;
		if (c->ssb_ph < 0) c->ssb_ph += 2 * M_PI;
		out = crealf(back);
		float a = fabsf(out);
		c->agc = a > c->agc ? c->agc + (a - c->agc) * 0.01 : c->agc * 0.99995;
		out = out / (float)(c->agc + 1e-4) * 0.2f;
		c->pwr_acc += crealf(w * conjf(w)); c->pwr_n++;
	} else {
		firc_push(&c->ch, y, &w);
		c->pwr_acc += crealf(w * conjf(w)); c->pwr_n++;
		if (c->mode == SDR_AM) {
			/* envelope detector (always computed: fallback while SAM is not locked) */
			float env = cabsf(w);
			c->am_car += (env - c->am_car) * 0.0005;
			c->am_dc += (env - c->am_dc) * 0.002;
			float env_out = c->am_car > 1e-6 ? (float)((env - c->am_dc) / c->am_car) * 0.35f : 0;
			out = env_out;
			if (c->sam_on) {
				/* synchronous AM: PLL on the carrier, demodulate the in-phase part */
				cf rot = w * ((float)cos(c->sam_ph) - (float)sin(c->sam_ph) * I);
				double err = atan2(cimagf(rot), crealf(rot) + 1e-12);
				c->sam_w += 0.00002 * err;
				if (c->sam_w > 0.02) c->sam_w = 0.02;
				if (c->sam_w < -0.02) c->sam_w = -0.02;
				c->sam_ph += c->sam_w + 0.01 * err;
				if (c->sam_ph > M_PI) c->sam_ph -= 2 * M_PI;
				if (c->sam_ph < -M_PI) c->sam_ph += 2 * M_PI;
				float re = crealf(rot);
				c->sam_lock += (re / (cabsf(rot) + 1e-12f) - c->sam_lock) * 0.0005;   /* ~1 locked, ~0 not */
				c->sam_car += (fabsf(re) - c->sam_car) * 0.0005;
				float sam_out;
				if (c->am_sb) {
					float a = sideband_select(c, rot, c->am_sb);
					c->sam_dc += (a - c->sam_dc) * 0.002;
					sam_out = c->sam_car > 1e-6 ? (float)((a - c->sam_dc) / c->sam_car) * 0.35f : 0;
				} else {
					c->sam_dc += (re - c->sam_dc) * 0.002;
					sam_out = c->sam_car > 1e-6 ? (float)((re - c->sam_dc) / c->sam_car) * 0.35f : 0;
				}
				/* blend to the envelope detector while the PLL is unlocked (fades, tuning) */
				float k = (float)((c->sam_lock - 0.55) / 0.3);
				k = k < 0 ? 0 : k > 1 ? 1 : k;
				out = k * sam_out + (1 - k) * env_out;
			}
		} else { /* NFM */
			cf p = w * conjf(c->last48);
			c->last48 = w;
			out = cargf(p) * (float)(AR / (2 * M_PI * 5000.0)) * 0.35f;
		}
	}
	if (c->anf_on && c->mode != SDR_NFM) out = anf_process(c, out);
	if (c->nr_level > 0) out = nr_process(c, out) * 1.2f;
	/* squelch with soft gate */
	float target = (c->squelch <= 0 || c->snr_db >= c->squelch) ? 1.0f : 0.0f;
	c->sq_gate += (target - c->sq_gate) * 0.002f;
	out *= c->sq_gate;
	if (out > 1) out = 1;
	if (out < -1) out = -1;
	audio_push(c, out, out);
}

static void wfm_set_bw(sdr_ctx *c, int bw);

static void spectrum_update(sdr_ctx *c)
{
	cf x[SPEC_N];
	for (int i = 0; i < SPEC_N; i++) {
		float w = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / SPEC_N);
		x[i] = c->specbuf[i] * w;
	}
	fft(x, SPEC_N);
	float tmp[SPEC_N];
	for (int i = 0; i < SPEC_N; i++) {
		int k = (i + SPEC_N / 2) % SPEC_N;
		float p = crealf(x[k] * conjf(x[k])) / ((float)SPEC_N * SPEC_N * 0.25f * 0.375f) + 1e-12f;
		tmp[i] = 10 * log10f(p);
	}
	for (int i = 0; i < SPEC_N; i++)
		c->spec_db[i] = c->spec_valid ? c->spec_db[i] * 0.6f + tmp[i] * 0.4f : tmp[i];
	c->spec_valid = 1;
	/* noise = 30th percentile; signal = peak within channel */
	float sorted[SPEC_N];
	memcpy(sorted, c->spec_db, sizeof sorted);
	/* partial selection */
	int kth = SPEC_N * 3 / 10;
	for (int i = 0; i <= kth; i++) {
		int mi = i;
		for (int j = i + 1; j < SPEC_N; j++) if (sorted[j] < sorted[mi]) mi = j;
		float t = sorted[i]; sorted[i] = sorted[mi]; sorted[mi] = t;
		if (i == kth) break;
	}
	double noise = sorted[kth];
	int half = (int)((c->bw / 2.0) / ((double)FS / SPEC_N));
	if (half < 1) half = 1;
	double pk = -200;
	for (int i = SPEC_N / 2 - half; i <= SPEC_N / 2 + half; i++) if (c->spec_db[i] > pk) pk = c->spec_db[i];
	c->noise_db = noise;
	c->snr_db = pk - noise;
	if (c->bw_settle > 0) c->bw_settle--;
	else if (c->mode == SDR_WFM && c->adaptive_fm && c->fm_bw_req == 0) {
		/* TEF6686-like steps: wide for clean signals, narrower as the signal-to-noise drops */
		double q = c->snr_db - (c->ims_on ? c->mp * 100 * 0.5 : 0);
		int want = q > 34 ? 236000 : q > 30 ? 200000 : q > 26 ? 168000 : q > 22 ? 133000 : q > 18 ? 114000 : q > 14 ? 97000 : q > 10 ? 84000 : 72000;
		/* hysteresis: only move one step when clearly past the threshold */
		if (want != c->fm_bw_cur) {
			static int cnt;
			if (++cnt >= 5) { wfm_set_bw(c, want); cnt = 0; }
		}
	}
	if (c->mode == SDR_WFM || c->dig) c->level_db = pk;
	else if (c->pwr_n) { c->level_db = 10 * log10(c->pwr_acc / c->pwr_n + 1e-12); c->pwr_acc = 0; c->pwr_n = 0; }
}

static void rx_cb(unsigned char *buf, uint32_t len, void *ctx)
{
	sdr_ctx *c = ctx;
	if (c->stop_req) { rtlsdr_cancel_async(c->dev); return; }
	if (c->sweeping) return;
	pthread_mutex_lock(&c->lk);
	if (c->reconfig) configure(c);
	if (c->mode == SDR_ADSB) {
		if (c->adsb) adsb_process(c->adsb, buf, (int)len, adsb_emit_cb, c);
		pthread_mutex_unlock(&c->lk);
		return;
	}
	int ovl = 0;
	for (uint32_t i = 0; i + 1 < len; i += 2) {
		if (buf[i] == 0 || buf[i] == 255) ovl++;
		cf x = lut[buf[i]] + lut[buf[i + 1]] * I;
		cf rot = (float)cos(c->nco) + (float)sin(c->nco) * I;
		c->nco += c->nco_step;
		if (c->nco > M_PI) c->nco -= 2 * M_PI;
		if (c->nco < -M_PI) c->nco += 2 * M_PI;
		cf z = x * rot;
		if (c->spec_skip > 0) c->spec_skip--;
		else {
			c->specbuf[c->spec_fill++] = z;
			if (c->spec_fill == SPEC_N) { c->spec_fill = 0; c->spec_skip = FS / 10; spectrum_update(c); }
		}
		cf a, b;
		if (!firc_push(&c->d1, z, &a)) continue;
		if (!firc_push(&c->d2, a, &b)) continue;
		if (c->mode == SDR_WFM) demod_wfm(c, b);
		else if (c->dig) dig_process1(c->dig, crealf(b), cimagf(b), adsb_emit_cb, c);
		else demod_narrow(c, b);
	}
	c->ovl_count = ovl;
	c->overload = ovl > (int)len / 2000;
	pthread_mutex_unlock(&c->lk);
}

static void *rx_main(void *a)
{
	sdr_ctx *c = a;
	rtlsdr_read_async(c->dev, rx_cb, c, 12, 65536);
	if (!c->sweeping) c->alive = 0;
	c->running = 0;
	return NULL;
}

static void start_rx(sdr_ctx *c)
{
	rtlsdr_reset_buffer(c->dev);
	c->alive = 1;
	c->running = 1;
	pthread_create(&c->thr, NULL, rx_main, c);
}

static void stop_rx(sdr_ctx *c)
{
	if (!c->running) return;
	/* cancel may be lost if read_async has not started yet: repeat until the thread ends */
	c->stop_req = 1;
	for (int i = 0; i < 300 && c->running; i++) {
		rtlsdr_cancel_async(c->dev);
		usleep(10000);
	}
	pthread_join(c->thr, NULL);
	c->stop_req = 0;
}

static void hw_tune(sdr_ctx *c)
{
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_center_freq(c->dev, (uint32_t)((int64_t)c->freq - c->off));
	pthread_mutex_unlock(&c->usb_lk);
}

/* ---------------- API ---------------- */

int sdr_device_count(void) { return (int)rtlsdr_get_device_count(); }

extern int rtlsdr_wrap_fd;

/* Android: open the dongle from a USB file descriptor (UsbDeviceConnection) */
sdr_ctx *sdr_open_fd(int fd, char *err, size_t errlen)
{
	rtlsdr_wrap_fd = fd;
	sdr_ctx *c = sdr_open(0, err, errlen);
	rtlsdr_wrap_fd = -1;
	return c;
}

sdr_ctx *sdr_open(int index, char *err, size_t errlen)
{
	if (err && errlen) err[0] = 0;
	if (rtlsdr_wrap_fd < 0 && sdr_device_count() <= index) { if (err) snprintf(err, errlen, "no-device"); return NULL; }
	sdr_ctx *c = calloc(1, sizeof *c);
	if (rtlsdr_open(&c->dev, (uint32_t)index) < 0) { if (err) snprintf(err, errlen, "busy"); free(c); return NULL; }
	for (int i = 0; i < 256; i++) lut[i] = (i - 127.5f) / 127.5f;
	pthread_mutex_init(&c->lk, NULL);
	pthread_mutex_init(&c->usb_lk, NULL);
	pthread_mutex_init(&c->a_lk, NULL);
	pthread_mutex_init(&c->iq_lk, NULL);
	c->dev_fs = FS;
	c->aud = calloc(AUD_FRAMES * 2, sizeof(float));
	c->tap_fd = -1;
	c->volume = 0.8f;
	c->stereo_on = 1;
	c->deemph_us = 50;
	c->adaptive_fm = 1;
	c->freq = 100000000;
	c->mode = SDR_WFM;
	c->bw = default_bw(SDR_WFM);
	rtlsdr_set_sample_rate(c->dev, FS);
	rtlsdr_set_tuner_gain_mode(c->dev, 0);
	configure(c);
	hw_tune(c);
	c->alive = 1;
	audio_open(c);
	start_rx(c);
	return c;
}

void sdr_close(sdr_ctx *c)
{
	if (!c) return;
	sdr_record_stop(c);
	stop_rx(c);
	audio_close(c);
	rtlsdr_close(c->dev);
	if (c->adsb) adsb_free(c->adsb);
	if (c->dig) dig_free(c->dig);
	free(c->aud);
	free(c);
}

int sdr_alive(sdr_ctx *c) { return c && c->alive; }

extern int r82xx_vga_code;

void sdr_set_gain(sdr_ctx *c, int g)
{
	pthread_mutex_lock(&c->usb_lk);
	if (g < 0) {
		r82xx_vga_code = -1;
		rtlsdr_set_tuner_gain_mode(c->dev, 0);
	} else {
		/* up to 49.6 dB: LNA + mixer; above that raise the IF VGA from 16.3 dB in ~3.5 dB steps */
		int extra = g > 496 ? g - 496 : 0;
		int code = 8 + (extra + 17) / 35;
		r82xx_vga_code = extra > 0 ? (code > 15 ? 15 : code) : -1;
		rtlsdr_set_tuner_gain_mode(c->dev, 1);
		rtlsdr_set_tuner_gain(c->dev, g > 496 ? 496 : g);
	}
	pthread_mutex_unlock(&c->usb_lk);
}

void sdr_set_bias_tee(sdr_ctx *c, int on)
{
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_bias_tee(c->dev, on);
	pthread_mutex_unlock(&c->usb_lk);
}

void sdr_set_ppm(sdr_ctx *c, int ppm)
{
	pthread_mutex_lock(&c->usb_lk);
	rtlsdr_set_freq_correction(c->dev, ppm);
	pthread_mutex_unlock(&c->usb_lk);
}

void sdr_tune(sdr_ctx *c, uint32_t f)
{
	pthread_mutex_lock(&c->lk);
	int old_off = c->off;
	c->freq = f;
	c->off = f < 1500000 ? -OFFSET : OFFSET;
	if (c->off != old_off) c->reconfig = 1;
	if (c->mode == SDR_WFM) {
		rds_reset(&c->rds);
		c->rds.last_hit_type = -1;
		c->pilot_i = 0;
		if (c->fm_bw_req == 0) wfm_set_bw(c, 236000); /* start wide, adapt once the signal is measured */
	}
	c->bw_settle = 10;
	c->spec_valid = 0;
	c->snr_db = 0;
	pthread_mutex_unlock(&c->lk);
	hw_tune(c);
	pthread_mutex_lock(&c->a_lk);
	c->a_fill = 0; c->a_rd = c->a_wr = 0;
	pthread_mutex_unlock(&c->a_lk);
}

uint32_t sdr_freq(sdr_ctx *c) { return c->freq; }

void sdr_set_mode(sdr_ctx *c, int mode, int bw)
{
	int newfs = mode_fs(mode);
	int ratechg = newfs != c->dev_fs;
	/* A digital decoder may want a different device sample rate; that needs the async reader
	   stopped (stop_rx joins the rx thread, so the lock must not be held while doing it). */
	if (ratechg) stop_rx(c);
	pthread_mutex_lock(&c->lk);
	c->mode = mode;
	c->bw = bw > 0 ? bw : default_bw(mode);
	c->reconfig = 1;
	pthread_mutex_unlock(&c->lk);
	if (ratechg) {
		c->dev_fs = newfs;
		pthread_mutex_lock(&c->usb_lk);
		rtlsdr_set_sample_rate(c->dev, (uint32_t)newfs);
		pthread_mutex_unlock(&c->usb_lk);
		hw_tune(c);
		start_rx(c);
	}
}

int sdr_poll_items(sdr_ctx *c, sdr_item *out, int max)
{
	int n = 0;
	pthread_mutex_lock(&c->iq_lk);
	while (n < max && c->iq_fill > 0) {
		out[n++] = c->itemq[c->iq_rd];
		c->iq_rd = (c->iq_rd + 1) % ITEMQ_N;
		c->iq_fill--;
	}
	pthread_mutex_unlock(&c->iq_lk);
	return n;
}

int sdr_mode_is_decoder(int mode) { return mode >= SDR_ADSB; }

uint32_t sdr_mode_home_freq(int mode)
{
	if (mode == SDR_ADSB) return 1090000000u;
	if (mode == SDR_AIS) return 162000000u;   /* midpoint of 161.975 / 162.025 */
	if (mode == SDR_ACARS) return 131525000u;  /* EU primary ACARS channel */
	if (mode == SDR_APRS) return 144800000u;   /* EU APRS */
	if (mode == SDR_ISM) return 433920000u;    /* 433 MHz ISM centre */
	if (mode == SDR_TETRA) return 390000000u;  /* European emergency TETRA band 380-400 MHz */
	if (mode == SDR_LRPT) return 137900000u;   /* Meteor-M N2-4 LRPT */
	return 0u;
}

void sdr_set_volume(sdr_ctx *c, float v) { c->volume = v; }
void sdr_set_muted(sdr_ctx *c, int m) { c->muted = m; }
void sdr_set_squelch(sdr_ctx *c, double s) { pthread_mutex_lock(&c->lk); c->squelch = s; pthread_mutex_unlock(&c->lk); }
void sdr_set_stereo(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->stereo_on = on; pthread_mutex_unlock(&c->lk); }

void sdr_set_deemphasis(sdr_ctx *c, int us)
{
	pthread_mutex_lock(&c->lk);
	c->deemph_us = us;
	c->reconfig = 1;
	pthread_mutex_unlock(&c->lk);
}

void sdr_set_noise_reduction(sdr_ctx *c, int level)
{
	pthread_mutex_lock(&c->lk);
	c->nr_level = level < 0 ? 0 : (level > 3 ? 3 : level);
	c->nr_init = 0;
	pthread_mutex_unlock(&c->lk);
}

void sdr_set_noise_blanker(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->nb_on = on; pthread_mutex_unlock(&c->lk); }
void sdr_set_sync_am(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->sam_on = on; pthread_mutex_unlock(&c->lk); }
void sdr_set_auto_notch(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->anf_on = on; memset(c->anf_w, 0, sizeof c->anf_w); pthread_mutex_unlock(&c->lk); }
void sdr_set_am_sideband(sdr_ctx *c, int sb) { pthread_mutex_lock(&c->lk); c->am_sb = sb < 0 || sb > 2 ? 0 : sb; pthread_mutex_unlock(&c->lk); }

void sdr_set_adaptive_fm(sdr_ctx *c, int on)
{
	pthread_mutex_lock(&c->lk);
	c->adaptive_fm = on;
	c->reconfig = 1;
	pthread_mutex_unlock(&c->lk);
}

int sdr_fm_bandwidth(sdr_ctx *c) { return c->fm_bw_cur; }

void sdr_set_fm_eq(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->eq_on = on; pthread_mutex_unlock(&c->lk); }
void sdr_set_fm_ims(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->ims_on = on; pthread_mutex_unlock(&c->lk); }
void sdr_set_softmute(sdr_ctx *c, int on) { pthread_mutex_lock(&c->lk); c->softmute_on = on; pthread_mutex_unlock(&c->lk); }

static const int gain_table[] = {0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254, 280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496};

int sdr_optimize_gain(sdr_ctx *c, volatile int *cancel)
{
	double best = -1e9;
	int bestg = -1;
	for (size_t i = 6; i < sizeof gain_table / sizeof gain_table[0]; i += 2) {
		if (cancel && *cancel) break;
		sdr_set_gain(c, gain_table[i]);
		usleep(350000);
		double acc = 0;
		for (int k = 0; k < 3; k++) {
			usleep(150000);
			pthread_mutex_lock(&c->lk);
			acc += c->snr_db - (c->overload ? 6 : 0);
			pthread_mutex_unlock(&c->lk);
		}
		acc /= 3;
		if (acc > best + 0.5) { best = acc; bestg = gain_table[i]; }
	}
	if (bestg >= 0) sdr_set_gain(c, bestg);
	return bestg;
}

void sdr_reset_rds(sdr_ctx *c)
{
	pthread_mutex_lock(&c->lk);
	rds_reset(&c->rds);
	c->rds.last_hit_type = -1;
	pthread_mutex_unlock(&c->lk);
}

void sdr_get_status(sdr_ctx *c, sdr_status *s)
{
	pthread_mutex_lock(&c->lk);
	s->level_db = c->level_db;
	s->snr_db = c->spec_valid ? c->snr_db : 0;
	s->noise_db = c->noise_db;
	s->stereo = c->mode == SDR_WFM && c->stereo_on && fabs(c->pilot_i) > 0.015;
	s->squelch_open = c->squelch <= 0 || c->snr_db >= c->squelch;
	s->overload = c->overload;
	s->freq = c->freq;
	s->mode = c->mode;
	s->fm_bw = c->fm_bw_cur;
	if (c->mode == SDR_WFM) {
		s->multipath = fmin(100, c->mp * 100 * 2);       /* scaled so a clean carrier reads ~0, heavy multipath ~100 */
		s->usn = c->mpx_p > 1e-9 ? fmin(100, 100 * sqrt(c->usn_p / c->mpx_p) * 3) : 0;
		s->offset_khz = c->mpx_dc * 75.0;
	}
	pthread_mutex_unlock(&c->lk);
}

static void rds_str(const uint8_t *in, int n, char *out, size_t osz)
{
	size_t o = 0;
	for (int i = 0; i < n && in[i] != 0x0d; i++) {
		const char *g = rds_g0[in[i]];
		size_t l = strlen(g);
		if (o + l + 1 >= osz) break;
		memcpy(out + o, g, l);
		o += l;
	}
	while (o > 0 && out[o - 1] == ' ') o--;
	out[o] = 0;
	/* trim leading spaces */
	size_t s = 0;
	while (out[s] == ' ') s++;
	if (s) memmove(out, out + s, o - s + 1);
}

void sdr_get_rds(sdr_ctx *c, sdr_rds *r)
{
	memset(r, 0, sizeof *r);
	pthread_mutex_lock(&c->lk);
	rds_t *d = &c->rds;
	r->synced = d->synced;
	r->groups = d->groups;
	r->bad_blocks = d->bad_blocks;
	r->has_pi = d->has_pi;
	r->pi = d->pi;
	r->pty = d->pty;
	r->tp = d->tp; r->ta = d->ta; r->ms = d->ms;
	if (d->ps_valid) rds_str(d->ps_full, 8, r->ps, sizeof r->ps);
	{
		uint8_t tmp[8];
		for (int i = 0; i < 8; i++) tmp[i] = (d->ps_mask & (1 << (i / 2))) ? d->ps[i] : ' ';
		rds_str(tmp, 8, r->ps_partial, sizeof r->ps_partial);
	}
	int len = d->rt_len > 0 ? d->rt_len : 64;
	uint8_t rt[64];
	for (int i = 0; i < 64; i++) rt[i] = d->rt[i] ? d->rt[i] : ' ';
	if (d->rt_mask) rds_str(rt, len, r->rt, sizeof r->rt);
	r->has_ct = d->has_ct;
	r->ct_year = d->ct_y; r->ct_month = d->ct_mo; r->ct_day = d->ct_d;
	r->ct_hour = d->ct_h; r->ct_min = d->ct_mi; r->ct_offset_half_hours = d->ct_off;
	r->naf = d->naf;
	memcpy(r->af, d->af, sizeof(int) * (size_t)d->naf);
	pthread_mutex_unlock(&c->lk);
}

int sdr_get_spectrum(sdr_ctx *c, float *out, int n, double *span)
{
	if (n > SPEC_N) n = SPEC_N;
	pthread_mutex_lock(&c->lk);
	int valid = c->spec_valid;
	for (int i = 0; i < n; i++) {
		/* max-decimate to n bins */
		int a = i * SPEC_N / n, b = (i + 1) * SPEC_N / n;
		float m = -200;
		for (int k = a; k < b; k++) if (c->spec_db[k] > m) m = c->spec_db[k];
		out[i] = valid ? m : -120;
	}
	pthread_mutex_unlock(&c->lk);
	if (span) *span = FS;
	return valid ? n : 0;
}

static void wav_header(FILE *f, uint32_t bytes)
{
	uint32_t v;
	uint16_t s;
	fseek(f, 0, SEEK_SET);
	fwrite("RIFF", 1, 4, f); v = 36 + bytes; fwrite(&v, 4, 1, f);
	fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
	s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
	v = AR; fwrite(&v, 4, 1, f); v = AR * 4; fwrite(&v, 4, 1, f);
	s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
	fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
}

int sdr_record_start(sdr_ctx *c, const char *path)
{
#ifdef _WIN32
	wchar_t wp[1024];
	MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024);
	FILE *f = _wfopen(wp, L"wb");
#else
	FILE *f = fopen(path, "wb");
#endif
	if (!f) return -1;
	wav_header(f, 0);
	pthread_mutex_lock(&c->lk);
	c->wav_bytes = 0;
	c->wav = f;
	pthread_mutex_unlock(&c->lk);
	return 0;
}

void sdr_record_stop(sdr_ctx *c)
{
	pthread_mutex_lock(&c->lk);
	FILE *f = c->wav;
	c->wav = NULL;
	uint32_t n = c->wav_bytes;
	pthread_mutex_unlock(&c->lk);
	if (f) { wav_header(f, n); fclose(f); }
}

void sdr_set_audio_tap(sdr_ctx *c, int fd) { c->tap_n = 0; c->tap_off = 0; c->tap_fd = fd; }

void sdr_free(void *p) { free(p); }

int sdr_sweep(sdr_ctx *c, double start, double stop, double res, float **out, double *first, double *binhz,
	volatile int *cancel, sdr_progress_cb cb, void *user)
{
	int nfft = 512;
	while (nfft < 8192 && (double)FS / nfft > res) nfft <<= 1;
	double bw = (double)FS / nfft;
	int keep = nfft * 3 / 4; /* central 75 % of each hop */
	double hop = keep * bw;
	int nbins = (int)ceil((stop - start) / bw);
	if (nbins < 1) return 0;
	float *o = malloc(sizeof(float) * (size_t)nbins);
	for (int i = 0; i < nbins; i++) o[i] = -150;
	c->sweeping = 1;
	stop_rx(c);
	int navg = 16;
	unsigned char *buf = malloc((size_t)nfft * 2 * (navg + 1) + 16384);
	cf *x = malloc(sizeof(cf) * nfft);
	float *acc = malloc(sizeof(float) * nfft);
	int hops = (int)ceil((stop - start) / hop);
	for (int h = 0; h < hops && !(cancel && *cancel); h++) {
		double center = start + h * hop + hop / 2;
		pthread_mutex_lock(&c->usb_lk);
		rtlsdr_set_center_freq(c->dev, (uint32_t)center);
		pthread_mutex_unlock(&c->usb_lk);
		rtlsdr_reset_buffer(c->dev);
		int n_read;
		rtlsdr_read_sync(c->dev, buf, 16384, &n_read); /* settle */
		int want = nfft * 2 * navg, got = 0;
		while (got < want) {
			int chunk = want - got;
			chunk = (chunk + 511) & ~511;
			if (rtlsdr_read_sync(c->dev, buf + got, chunk, &n_read) < 0 || n_read <= 0) break;
			got += n_read;
		}
		memset(acc, 0, sizeof(float) * nfft);
		int frames = got / (nfft * 2);
		for (int fr = 0; fr < frames; fr++) {
			const unsigned char *b = buf + (size_t)fr * nfft * 2;
			for (int i = 0; i < nfft; i++) {
				float w = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / nfft);
				x[i] = (lut[b[2 * i]] + lut[b[2 * i + 1]] * I) * w;
			}
			fft(x, nfft);
			for (int i = 0; i < nfft; i++) acc[i] += crealf(x[i] * conjf(x[i]));
		}
		if (frames == 0) continue;
		/* remove DC spike */
		acc[0] = (acc[1] + acc[nfft - 1]) / 2;
		for (int i = -keep / 2; i < keep / 2; i++) {
			int k = (i + nfft) % nfft;
			double f = center + i * bw;
			int ob = (int)floor((f - start) / bw);
			if (ob < 0 || ob >= nbins) continue;
			float p = acc[k] / frames / ((float)nfft * nfft * 0.25f * 0.375f) + 1e-12f;
			o[ob] = 10 * log10f(p);
		}
		if (cb) cb((double)(h + 1) / hops, user);
	}
	free(buf); free(x); free(acc);
	/* restore receiver */
	pthread_mutex_lock(&c->lk);
	c->reconfig = 1;
	pthread_mutex_unlock(&c->lk);
	hw_tune(c);
	c->sweeping = 0;
	start_rx(c);
	*out = o;
	*first = start;
	*binhz = bw;
	return nbins;
}

int sdr_image_info(sdr_ctx *c, int ch, int *apid, int *rows)
{
	int w = 0;
	if (apid) *apid = -1;
	if (rows) *rows = 0;
	pthread_mutex_lock(&c->lk);
	struct lrpt *l = c->dig ? dig_lrpt(c->dig) : NULL;
	if (l && ch >= 0 && ch < LRPT_CHANNELS) {
		lrpt_status st;
		lrpt_get_status(l, &st);
		if (apid) *apid = st.apid[ch];
		if (rows) *rows = st.rows[ch];
		w = st.rows[ch] > 0 ? LRPT_WIDTH : 0;
	}
	pthread_mutex_unlock(&c->lk);
	return w;
}

int sdr_image_copy(sdr_ctx *c, int ch, uint8_t *dst, int max_rows)
{
	int n = 0;
	pthread_mutex_lock(&c->lk);
	struct lrpt *l = c->dig ? dig_lrpt(c->dig) : NULL;
	if (l) n = lrpt_copy_channel(l, ch, dst, max_rows);
	pthread_mutex_unlock(&c->lk);
	return n;
}
