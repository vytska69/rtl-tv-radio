/*
 * sdrcore - general radio receiver for RTL-SDR. GPL-3.0-or-later
 *
 * IQ 1.92 MS/s -> NCO shift -> FIR /4 (480k) -> FIR /2 (240k)
 *   WFM: FM discriminator -> MPX: mono, 19 kHz pilot PLL, stereo (38 kHz), RDS (57 kHz BPSK)
 *   NFM/AM/SSB/CW: FIR /5 -> 48k channel filter -> demod
 * Audio: 48 kHz stereo float -> CoreAudio (macOS) / waveOut (Windows)
 */
#include "sdrcore.h"
#include "rdstables.h"
#include "adsb.h"
#include "gsm.h"
#include "lte.h"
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
#include <time.h>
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

/* IQ offset (station - LO) */
static int default_off(uint32_t f)
{
	return f < 1500000 ? -OFFSET : OFFSET;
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
	long a_under;                      /* audio callbacks that ran out of samples */
	long iq_skip;                      /* after a tune: stale/settling IQ dropped */
	int a_prime;                       /* refilling the cushion after an underrun */
	double a_ratio, a_frac;            /* drift-compensating read rate, fractional read position */
	int fm_bw_req;           /* 0 = auto */
	int fm_bw_cur;
	int bw_votes;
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
	/* FM hiss control: audio-domain quality from the empty 16-18.5 kHz MPX gap, quality-driven blend/high blend/high-cut */
	firc gap1, gap2; double gap_ph;
	double gap_p, qa, s_lp, hc_l2, hc_r2, hc_fc;
	int fm_hiss;             /* 0 off, 1 normal, 2 strong */
	int sweep_passes;        /* 0 auto, 1 force single pass */
	int gain_req;            /* manual gain request (tenths of dB), -1 = automatic */
	int agc_on, agc_idx, agc_quiet, agc_hot, agc_prev_rail;
	double agc_pow; long agc_run;  /* own gain control (replaces the tuner AGC) */
	long agc_near, agc_n;
	double agc_t;
	/* model-based FM noise reducer (mono and difference signals, 512-point STFT at 48 kS/s) */
	float fn_in[2][512], fn_out[2][1024], fn_g[2][257], fn_pp[2][257], fn_ga[2][257], fn_h2[257];
	int fn_pos, fn_init;
	double nb_avg; int nb_hold;
	double sam_ph, sam_w, sam_car, sam_dc;
	/* noise reduction STFT */
	float nr_in[512], nr_out[1024], nr_noise[257], nr_psd[257], nr_gain[257];
	int nr_pos, nr_init;

	/* digital decoders */
	int dev_fs;              /* device sample rate currently applied (FS for analog modes) */
	struct adsb *adsb;
	struct dab *dab;         /* SDR_DAB receiver (raw 2.048 MS/s path) */
	unsigned dab_dls_seen;   /* dynamic label change counter already put into the items feed */
	uint32_t dab_sel;        /* service chosen by the app (survives retunes and decoder rebuilds) */
	float dab_prev_l, dab_prev_r, dab_phase;   /* 32 kHz -> 48 kHz resampler state */
	struct gsm *gsm;         /* SDR_GSM cell scanner (raw IQ path) */
	struct lte *lte;         /* SDR_LTE cell scanner (raw IQ path) */
	uint32_t lte_freq;       /* frequency the LTE decoder was last reset for */
	int lte_skip;            /* bytes to drop after a retune (old-frequency samples) */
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

static void lte_emit_cb(void *user, const lte_cell *e)
{
	sdr_item it;
	memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_CELL;
	it.id = ((uint32_t)e->earfcn << 9) | (uint32_t)e->pci;
	it.flags = (4 << 8) | (e->mib_ok ? 2 : 0);
	snprintf(it.title, sizeof it.title, "LTE PCI %d", e->pci);
	if (e->mib_ok)
		snprintf(it.text, sizeof it.text, "EARFCN %d (band %d, %.1f MHz), %.0f MHz wide, %d antenna ports, RSRQ %.0f dB, SINR %.0f dB",
			e->earfcn, e->band, e->freq_hz / 1e6, e->bw_mhz, e->ports, e->rsrq_db, e->sinr_db);
	else
		snprintf(it.text, sizeof it.text, "EARFCN %d (band %d, %.1f MHz), cell id only, RSRQ %.0f dB",
			e->earfcn, e->band, e->freq_hz / 1e6, e->rsrq_db);
	it.v1 = e->rsrp_dbfs; it.v2 = e->rsrq_db; it.v3 = e->sinr_db;
	item_push((sdr_ctx *)user, &it);
}

/* device sample rate a mode needs */
static int mode_fs(int mode) { return mode == SDR_DAB ? DAB_FS : mode == SDR_ADSB ? ADSB_FS : mode == SDR_GSM ? GSM_FS : mode == SDR_LTE ? LTE_FS : FS; }

/* narrowband digital decoders that consume the 240 kHz stage-2 stream */
static int mode_is_narrow_digital(int mode)
{
	return mode == SDR_AIS || mode == SDR_POCSAG || mode == SDR_ACARS || mode == SDR_APRS || mode == SDR_ISM || mode == SDR_TETRA || mode == SDR_LRPT || mode == SDR_DMR || mode == SDR_SONDE;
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

/* DAB audio: interleaved stereo int16 at 48 kHz (32 kHz for some DAB+ services: resampled) */
static void sdr_dab_audio(void *user, const int16_t *pcm, int frames, int rate, int ch)
{
	sdr_ctx *c = user;
	(void)ch;
	if (rate == AR) {
		for (int i = 0; i < frames; i++) audio_push(c, pcm[2 * i] * (1.0f / 32768.0f), pcm[2 * i + 1] * (1.0f / 32768.0f));
		return;
	}
	if (rate <= 0) return;
	float step = (float)rate / (float)AR;
	for (int i = 0; i < frames; i++) {
		float l = pcm[2 * i] * (1.0f / 32768.0f), r = pcm[2 * i + 1] * (1.0f / 32768.0f);
		while (c->dab_phase < 1.0f) {
			audio_push(c, c->dab_prev_l + (l - c->dab_prev_l) * c->dab_phase, c->dab_prev_r + (r - c->dab_prev_r) * c->dab_phase);
			c->dab_phase += step;
		}
		c->dab_phase -= 1.0f;
		c->dab_prev_l = l;
		c->dab_prev_r = r;
	}
}

static void audio_fill(sdr_ctx *c, float *out, unsigned frames)
{
	float v = c->muted ? 0 : c->volume;
	unsigned got = 0;
	pthread_mutex_lock(&c->a_lk);
	/* keep latency bounded */
	while (c->a_fill > AR / 2) { c->a_rd = (c->a_rd + 1) % AUD_FRAMES; c->a_fill--; }
	/* jitter cushion: the USB/DSP side delivers audio in bursts; after running dry, wait until
	   150 ms are queued before playing again */
	if (c->a_prime && c->a_fill >= AR * 9 / 50) c->a_prime = 0;   /* 180 ms */
	/* clock drift: the dongle's and the sound card's clocks differ slightly, so the queue slowly
	   drains (or fills) and ran dry every few seconds (heard as stutter). Read it at a rate trimmed by
	   up to +-2 % to hold ~180 ms queued (a re-tune leaves ~110 ms without new audio: 55 ms tuner I2C, 40 ms stale IQ, 11 ms filter fill) (linear interpolation; inaudible pitch change). */
	double tgt = 1.0 + 0.01 * ((double)c->a_fill - AR * 0.18) / (AR * 0.06);   /* ~6 s recovery */
	if (tgt > 1.02) tgt = 1.02;     /* +-2 % only while far off (after a re-tune); drift itself needs ~0.01 % */
	if (tgt < 0.98) tgt = 0.98;
	if (c->a_ratio <= 0) c->a_ratio = 1;
	c->a_ratio += (tgt - c->a_ratio) * 0.02;
	while (!c->a_prime && got < frames && c->a_fill > 1) {
		int r0 = c->a_rd, r1 = (c->a_rd + 1) % AUD_FRAMES;
		float f = (float)c->a_frac;
		out[got * 2] = (c->aud[r0 * 2] + (c->aud[r1 * 2] - c->aud[r0 * 2]) * f) * v;
		out[got * 2 + 1] = (c->aud[r0 * 2 + 1] + (c->aud[r1 * 2 + 1] - c->aud[r0 * 2 + 1]) * f) * v;
		got++;
		c->a_frac += c->a_ratio;
		while (c->a_frac >= 1.0 && c->a_fill > 1) { c->a_frac -= 1.0; c->a_rd = r1; r1 = (r1 + 1) % AUD_FRAMES; c->a_fill--; }
	}
	if (got < frames) { c->a_under++; c->a_prime = 1; }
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

/* channel filter cutoff; the widest setting is a pure delay (sinc at Nyquist = unit impulse) */
static double wch_cut(int bw) { return bw >= 230000 ? 0.5 : (bw / 2.0) / FS2; }

/* (re)build filters for the current mode; called with lk held */
static void hil_design(void);
static void configure(sdr_ctx *c)
{
	if (c->dab && c->mode != SDR_DAB) { dab_free(c->dab); c->dab = NULL; }   /* leaving DAB */
	if (c->mode == SDR_DAB) {
		/* OFDM block centred on the tuned frequency: no offset (DAB has no carrier at DC) */
		c->off = 0;
		if (!c->dab) {
			c->dab = dab_new();
			if (c->dab) { dab_set_audio_cb(c->dab, sdr_dab_audio, c); dab_select_service(c->dab, c->dab_sel); }
		}
		if (c->dig) { dig_free(c->dig); c->dig = NULL; }
		c->spec_valid = 0;
		c->reconfig = 0;
		return;
	}
	if (c->mode == SDR_LTE) {
		/* the LTE carrier is tuned to DC: its DC subcarrier is unused, so the LO leak lands
		   where it does no harm. Digital offsets of +-100 kHz absorb a carrier centre that a
		   power sweep put up to three raster steps off. */
		static const int offs[7] = { -300000, -200000, -100000, 0, 100000, 200000, 300000 };
		c->off = 0;
		if (!c->lte) c->lte = lte_new();
		if (c->lte) {
			lte_set_offsets(c->lte, offs, 7);
			lte_reset(c->lte, (double)c->freq);
		}
		c->lte_freq = c->freq;
		c->lte_skip = 2 * (FS / 4);   /* 250 ms: the USB queue still holds the old carrier */
		if (c->dig) { dig_free(c->dig); c->dig = NULL; }
		c->spec_valid = 0;
		c->reconfig = 0;
		return;
	}
	if (c->gsm && c->mode != SDR_GSM) { gsm_free(c->gsm); c->gsm = NULL; }
	if (c->mode == SDR_GSM) {
		/* raw 1.083 MS/s IQ straight into the decoder; it mixes the carrier (at +off) to DC itself.
		   Rebuilt on every tune: one decoder = one carrier. */
		c->off = default_off(c->freq);
		if (c->gsm) gsm_free(c->gsm);
		c->gsm = gsm_new(c->freq, c->off);
		if (c->dig) { dig_free(c->dig); c->dig = NULL; }
		c->spec_valid = 0;
		c->reconfig = 0;
		return;
	}
	if (c->mode == SDR_ADSB) {
		/* magnitude (PPM) demod: offset-invariant, so just keep the signal off DC */
		c->off = OFFSET;
		if (!c->adsb) c->adsb = adsb_new();
		if (c->dig) { dig_free(c->dig); c->dig = NULL; }
		c->spec_valid = 0;
		c->reconfig = 0;
		return;
	}
	c->off = default_off(c->freq);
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
		firc_init(&c->wch, 97, 1, wch_cut(c->fm_bw_cur));
		c->blend = 0;
		/* gap meter: mix 17.2 kHz to DC, 240k -> 24k, then +-1.05 kHz (pilot is 1.8 kHz away, 15 kHz audio 2.2 kHz) */
		firc_init(&c->gap1, 48, 10, 2500.0 / FS2);
		firc_init(&c->gap2, 301, 1, 1050.0 / 24000.0);
		c->gap_ph = 0;
		memset(c->fn_in, 0, sizeof c->fn_in); memset(c->fn_out, 0, sizeof c->fn_out);
		c->fn_pos = 0; c->fn_init = 0;
		/* power response of the 15 kHz audio filter at each STFT bin (the noise model must follow it) */
		for (int k = 0; k <= 256; k++) {
			double re = 0, im = 0, w = 2 * M_PI * (k * (double)AR / 512) / FS2;
			for (int i = 0; i < c->mono.n; i++) { re += c->mono.h[i] * cos(w * i); im -= c->mono.h[i] * sin(w * i); }
			c->fn_h2[k] = (float)(re * re + im * im);
		}
		c->gap_p = 1e-3; c->qa = 30; c->s_lp = 0; c->hc_l2 = c->hc_r2 = 0; c->hc_fc = 15000;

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
	/* only the taps change: the delay line keeps its samples and the length (delay) stays the same,
	   so a bandwidth step is inaudible instead of a click */
	design_lp(c->wch.h, c->wch.n, wch_cut(bw));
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

/* Model-based FM noise reducer. The gap meter gives the noise density at 17.2 kHz in the MPX; above the
   FM threshold that noise is parabolic (density ~ f^2), so the noise in every audio bin of the mono signal
   (f^2) and of the stereo difference signal ((38k-f)^2 + (38k+f)^2) is known without looking at the music.
   Near and below the threshold the clicks make it flat; the flat share is a function of the quality
   (measured on the bench). Because the estimate never learns from the programme, held notes are not eaten;
   only what is below the predicted noise is pulled down (decision-directed Wiener gain, floor per mode). */
static double st_lo = 50;
static void fm_nr(sdr_ctx *c, float *m, float *sd)
{
	static float win[512];
	static int win_init;
	if (!win_init) { for (int i = 0; i < 512; i++) win[i] = sqrtf(0.5f - 0.5f * cosf(2 * (float)M_PI * i / 512)); win_init = 1; }
	c->fn_in[0][c->fn_pos + 256] = *m;
	c->fn_in[1][c->fn_pos + 256] = *sd;
	*m = c->fn_out[0][c->fn_pos];
	*sd = c->fn_out[1][c->fn_pos];
	if (++c->fn_pos < 256) return;
	c->fn_pos = 0;
	const double fg = 17200, K = 6095;     /* K: bench calibration, model -> |FFT|^2 with this window */
	double phi = 1 / (1 + exp((c->qa - 25.5) / 2.5));   /* flat (click) share of the gap noise */
	/* natural-sounding settings: a constant, moderate floor (the remaining hiss keeps its colour, it is just
	   quieter), no over-subtraction on Normal, and gains smoothed across frequency and time so nothing swirls */
	float gfloor = c->fm_hiss == 2 ? 0.18f : 0.32f, over = c->fm_hiss == 2 ? 1.25f : 1.0f;
	for (int ch = 0; ch < 2; ch++) {
		cf X[512];
		float graw[257], gs[257];
		for (int i = 0; i < 512; i++) X[i] = c->fn_in[ch][i] * win[i];
		fft(X, 512);
		for (int k = 0; k <= 256; k++) {
			double f = k * (double)AR / 512;
			double shape = ch == 0 ? (f / fg) * (f / fg) : ((38000 - f) * (38000 - f) + (38000 + f) * (38000 + f)) / (fg * fg);
			double flat = ch == 0 ? 1.0 : 1.4;
			double N = K * c->gap_p * c->fn_h2[k] * ((1 - phi) * shape + phi * flat) * over + 1e-15;
			double P = crealf(X[k] * conjf(X[k]));
			if (!c->fn_init) { c->fn_g[ch][k] = 1; c->fn_pp[ch][k] = (float)P; c->fn_ga[ch][k] = 1; }
			double post = P / N;
			double prio = 0.98 * c->fn_g[ch][k] * c->fn_g[ch][k] * c->fn_pp[ch][k] / N + 0.02 * fmax(post - 1, 0);
			float g = (float)(prio / (1 + prio));
			c->fn_g[ch][k] = g; c->fn_pp[ch][k] = (float)P;
			graw[k] = g;
		}
		/* smooth across frequency: ~5 bins (470 Hz) at low end, wider (up to 15 bins) higher up */
		for (int k = 0; k <= 256; k++) {
			int w = 2 + k / 24;
			float acc = 0; int n = 0;
			for (int j = k - w; j <= k + w; j++) if (j >= 0 && j <= 256) { acc += graw[j]; n++; }
			gs[k] = fmaxf(acc / n, graw[k]);   /* smoothing may only lift a bin, never pull real signal down */
		}
		for (int k = 0; k <= 256; k++) {
			float g = gs[k] < gfloor ? gfloor : gs[k];
			float *ga = &c->fn_ga[ch][k];
			*ga += (g - *ga) * (g > *ga ? 0.5f : 0.06f);     /* opens in ~10 ms, closes in ~90 ms: no pumping */
			X[k] *= *ga;
			if (k > 0 && k < 256) X[512 - k] *= *ga;
		}
		for (int i = 0; i < 512; i++) X[i] = conjf(X[i]);
		fft(X, 512);
		memmove(c->fn_out[ch], c->fn_out[ch] + 256, 256 * sizeof(float));
		memset(c->fn_out[ch] + 256, 0, 768 * sizeof(float));
		for (int i = 0; i < 512; i++) c->fn_out[ch][i] += crealf(X[i]) / 512 * win[i];
		memmove(c->fn_in[ch], c->fn_in[ch] + 256, 256 * sizeof(float));
	}
	c->fn_init = 1;
}

/* Multipath share of the carrier's envelope ripple. Noise ripples the envelope too: on the bench (clean
   FM + white noise, no multipath) the indicator followed 2.0 * 10^(-SNR/20) (0.07 at 29 dB spectrum SNR,
   0.18 at 20 dB, 0.30 at 15 dB) and iMS took that for multipath, so weak stations were squeezed into the narrowest IF
   filter (72 kHz) where the bench (hiss control on) measured up to 7 dB more hiss and more clicks than with
   the filter the SNR rule alone picks. Only the ripple that noise does not explain is counted. */
static double mp_excess(sdr_ctx *c)
{
	return fmax(0, c->mp - 2.0 * pow(10, -c->snr_db / 20));
}

#ifdef FM_BENCH
void (*fm_bench_hook)(float m, float sd, double gap_p);
#endif
static void demod_wfm(sdr_ctx *c, cf z0)
{
	cf z;
	firc_push(&c->wch, z0, &z);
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
		/* audio quality: broadcast audio stops at 15 kHz and the pilot sits at 19 kHz, so whatever is found
		   at 16-18.5 kHz is noise (or multipath distortion) - exactly what the listener would hear as hiss */
		cf gm = mpx * ((float)cos(c->gap_ph) - (float)sin(c->gap_ph) * I), g1, g2;
		c->gap_ph += 2 * M_PI * 17200.0 / FS2;
		if (c->gap_ph > M_PI) c->gap_ph -= 2 * M_PI;
		if (firc_push(&c->gap1, gm, &g1) && firc_push(&c->gap2, g1, &g2))
			c->gap_p += (crealf(g2 * conjf(g2)) - c->gap_p) * 0.0003;   /* ~140 ms at 24 kS/s */
	}
	float m, sd;
	int got = firr_push(&c->mono, mpx, &m);
	int got2 = firr_push(&c->stereo, dsb, &sd);
	if (!got || !got2) return;
#ifdef FM_BENCH
	if (fm_bench_hook) fm_bench_hook(m, sd, c->gap_p);
#endif
	if (c->fm_hiss) fm_nr(c, &m, &sd);
	int stereo = c->stereo_on && fabs(c->pilot_i) > 0.015;
	/* audio-domain quality in dB: full-deviation tone power (0.5) against the gap noise, scaled from the
	   2.4 kHz measuring band to the 15 kHz audio band */
	double qa = 10 * log10(0.5 / (c->gap_p * (15000.0 / 2100.0) + 1e-12));
	c->qa += (qa - c->qa) * 0.002;
	/* effective quality: with iMS, multipath counts as lost signal-to-noise */
	double q = c->snr_db - (c->ims_on ? c->mp * 100 * 0.8 : 0);
	int adapt = c->adaptive_fm || c->ims_on;
	double target, s_fc, hc_fc;
	if (c->fm_hiss) {
		/* stereo costs ~20 dB of hiss: keep it only where the gap says there is room for it */
		double strong = c->fm_hiss == 2 ? 6 : 0;
		double qq = c->qa - strong;
		/* measured on the bench: stereo hiss ~ -(qa - 17) dB, mono ~ -(qa + 13) dB re a -20 dBFS tone.
		   Full stereo only when its hiss stays below ~-50 dB (qa 66); mono below qa 50 (stereo would be -33 dB). */
		target = stereo ? fmin(1, fmax(0, (qq - st_lo) / 16)) : 0;
		s_fc = 1500 + (15000 - 1500) * fmin(1, fmax(0, (qq - st_lo) / 20)); /* high blend: L-R loses its top first */
		hc_fc = 4000 + (15000 - 4000) * fmin(1, fmax(0, (qq - 22) / 18)); /* mono high-cut below qa 40 */
	} else {
		target = stereo ? (adapt ? fmin(1, fmax(0, (q - 20) / 12)) : 1) : 0;
		s_fc = 15000;
		hc_fc = adapt && q < 35 ? 3000 + (15000 - 3000) * fmin(1, fmax(0, (q - 12) / 23)) : 15000;
	}
	c->blend += (target - c->blend) * 0.0005;
	float k = (float)c->blend;
	/* high blend: low-pass the difference signal */
	if (s_fc < 14900) {
		double a = 1 - exp(-2 * M_PI * s_fc / AR);
		c->s_lp += (sd - c->s_lp) * a;
		sd = (float)c->s_lp;
	} else c->s_lp = sd;
	float l = m + k * sd, r = m - k * sd;
	c->de_l += (l - c->de_l) * c->de_a;
	c->de_r += (r - c->de_r) * c->de_a;
	float ol = (float)c->de_l, orr = (float)c->de_r;
	/* adaptive high-cut, 2nd order (two cascaded 1-pole sections, 12 dB/octave) */
	c->hc_fc += (hc_fc - c->hc_fc) * 0.0005;
	if (c->hc_fc < 14900) {
		double a = 1 - exp(-2 * M_PI * c->hc_fc / AR);
		c->hc_l += (ol - c->hc_l) * a;  c->hc_r += (orr - c->hc_r) * a;
		if (c->fm_hiss) { c->hc_l2 += (c->hc_l - c->hc_l2) * a; c->hc_r2 += (c->hc_r - c->hc_r2) * a; ol = (float)c->hc_l2; orr = (float)c->hc_r2; }
		else { ol = (float)c->hc_l; orr = (float)c->hc_r; }
	} else {
		c->hc_l = c->hc_l2 = ol; c->hc_r = c->hc_r2 = orr;
	}
	/* soft mute: up to -20 dB on very poor signals */
	double smq = c->fm_hiss ? c->qa - 10 : c->snr_db;
	double smt = c->softmute_on ? fmin(1, fmax(0.1, (smq - 4) / 12)) : 1;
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
static void agc_retune(sdr_ctx *c);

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
		/* with the hiss control on, only ripple that noise does not explain narrows the filter (bench: less hiss,
		   fewer clicks); without it the old rule stays (there the narrow filter was what kept clicks down) */
		double q = c->snr_db - (c->ims_on ? (c->fm_hiss ? mp_excess(c) : c->mp) * 100 * 0.5 : 0);
		static const int bws[8] = {72000, 84000, 97000, 114000, 133000, 168000, 200000, 236000};
		static const double thr[8] = {-99, 10, 14, 18, 22, 26, 30, 34};   /* lower edge of each step */
		int cur = 0;
		for (int i = 0; i < 8; i++) if (bws[i] == c->fm_bw_cur) cur = i;
		/* hysteresis: widen only 2 dB above the next step's edge, narrow only 1 dB below the current one,
		   and only after the same decision 5 times in a row (0.5 s) */
		int want = cur;
		if (cur < 7 && q > thr[cur + 1] + 2) want = cur + 1;
		else if (cur > 0 && q < thr[cur] - 1) want = cur - 1;
		if (want != cur) { if (++c->bw_votes >= 5) { wfm_set_bw(c, bws[want]); c->bw_votes = 0; } }
		else c->bw_votes = 0;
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
	if (c->mode == SDR_DAB) {
		uint32_t skip = 0;
		if (c->iq_skip > 0) {   /* stale IQ of the previous block still queued in USB */
			skip = (uint32_t)c->iq_skip < len / 2 ? (uint32_t)c->iq_skip : len / 2;
			c->iq_skip -= skip;
		}
		int ovl = 0;
		for (uint32_t i = skip * 2; i + 1 < len; i += 2) {   /* feed the gain control like the analog path */
			int rail = buf[i] == 0 || buf[i] == 255 || buf[i + 1] == 0 || buf[i + 1] == 255;
			ovl += buf[i] == 0 || buf[i] == 255;
			c->agc_near += rail;
			c->agc_run += rail & c->agc_prev_rail;
			c->agc_prev_rail = rail;
			float vi = buf[i] - 127.5f, vq = buf[i + 1] - 127.5f;
			c->agc_pow += vi * vi + vq * vq;
		}
		c->agc_n += (len - skip * 2) / 2;
		c->overload = ovl > (int)len / 2000;
		if (c->dab && len > skip * 2) {
			dab_process(c->dab, buf + skip * 2, (int)(len - skip * 2));
			dab_status ds;
			dab_get_status(c->dab, &ds);
			if (ds.dls_count != c->dab_dls_seen) {   /* new dynamic label: into the decoded-items feed */
				c->dab_dls_seen = ds.dls_count;
				if (ds.dls[0]) {
					sdr_item it;
					memset(&it, 0, sizeof it);
					it.t = (double)time(NULL);
					it.kind = SDR_IT_LOG;
					it.id = ds.sel_sid;
					snprintf(it.title, sizeof it.title, "DAB %s", ds.ensemble);
					snprintf(it.text, sizeof it.text, "%s", ds.dls);
					item_push(c, &it);
				}
			}
		}
		pthread_mutex_unlock(&c->lk);
		return;
	}
	if (c->mode == SDR_ADSB) {
		if (c->adsb) adsb_process(c->adsb, buf, (int)len, adsb_emit_cb, c);
		pthread_mutex_unlock(&c->lk);
		return;
	}
	if (c->mode == SDR_LTE) {
		if (c->lte) {
			if (c->lte_freq != c->freq) {      /* retuned: forget cells, drop ~40 ms of old samples */
				lte_reset(c->lte, (double)c->freq);
				c->lte_freq = c->freq;
				c->lte_skip = 2 * (FS / 4);   /* 250 ms: the USB queue still holds the old carrier */
			}
			uint32_t o = 0;
			if (c->lte_skip > 0) { o = (uint32_t)c->lte_skip < len ? (uint32_t)c->lte_skip : len; c->lte_skip -= (int)o; }
			if (o < len) lte_process(c->lte, buf + o, (int)(len - o), lte_emit_cb, c);
		}
		pthread_mutex_unlock(&c->lk);
		return;
	}
	if (c->mode == SDR_GSM) {
		uint32_t skip = 0;   /* after a tune: stale IQ from the previous carrier */
		if (c->iq_skip > 0) { skip = (uint64_t)c->iq_skip * 2 < len ? (uint32_t)c->iq_skip * 2 : len; c->iq_skip -= skip / 2; }
		if (c->gsm && skip < len) gsm_process(c->gsm, buf + skip, (int)(len - skip), adsb_emit_cb, c);
		pthread_mutex_unlock(&c->lk);
		return;
	}
	int ovl = 0;
	for (uint32_t i = 0; i + 1 < len; i += 2) {
		/* right after a tune: samples from the old frequency still queued in USB plus the tuner PLL
		   settling. Dropped (not muted): the audio queue's cushion keeps playing the old station meanwhile,
		   so the change is seamless instead of a loud burst followed by a quiet limiter recovery */
		if (c->iq_skip > 0) { c->iq_skip--; continue; }
		if (buf[i] == 0 || buf[i] == 255) ovl++;
		{
			int rail = buf[i] == 0 || buf[i] == 255 || buf[i + 1] == 0 || buf[i + 1] == 255;
			c->agc_near += rail;
			c->agc_run += rail & c->agc_prev_rail;   /* rails on consecutive pairs = real clipping */
			c->agc_prev_rail = rail;
			float vi = buf[i] - 127.5f, vq = buf[i + 1] - 127.5f;
			c->agc_pow += vi * vi + vq * vq;
		}
		cf x = lut[buf[i]] + lut[buf[i + 1]] * I;
		cf rot = (float)cos(c->nco) + (float)sin(c->nco) * I;
		c->nco += c->nco_step;
		if (c->nco > M_PI) c->nco -= 2 * M_PI;
		if (c->nco < -M_PI) c->nco += 2 * M_PI;
		cf z = x * rot;
		/* noise blanker at the full 1.92 MS/s rate, before any filtering: an impulse is only a few
		   samples (~4 us) wide here, so blanking costs about 1 % of the time instead of 100 us holes
		   after decimation (which chopped the carrier into a ~500 Hz buzz). Threshold: |z|^2 > 25 x mean
		   power (|z| > 5 x rms, not reached by noise or a sum of stations); the mean follows the level
		   with each sample clamped at 4x, so impulses barely move it while a gain step is followed within
		   ~10 ms. Two samples of delay so the leading edge is blanked too, then 10 samples after the last
		   trigger (tuner IF ringing). The station sits at DC here, so a hole is filled with a ~8 kHz
		   low-pass of the clean samples before it instead of zero: the carrier is not chopped. */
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
	c->agc_n += len / 2;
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

/* Set the tuner LO (call with usb_lk held). Below 28.8 MHz (V4 upconverter path) the R828D IF filter must
   not be left on "auto": measured at LO 1.2 MHz, auto left the ADC at ~2 LSB rms whatever the gain (gain
   20.7 -> 44.5 dB changed nothing, MW stations buried in quantisation noise); any fixed bandwidth from
   550 kHz to 1.2 MHz gave 16-19 LSB and +6..+16 dB carrier-to-noise on real MW stations. 1.2 MHz keeps
   the whole +-850 kHz offset range usable (LW 225 kHz at -825 kHz). */
static void set_lo(sdr_ctx *c, uint32_t lo)
{
	rtlsdr_set_center_freq(c->dev, lo);
}

static void hw_tune(sdr_ctx *c)
{
	pthread_mutex_lock(&c->usb_lk);
	set_lo(c, (uint32_t)((int64_t)c->freq - c->off));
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
	c->fm_hiss = 1;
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
	if (c->gsm) gsm_free(c->gsm);
	if (c->lte) lte_free(c->lte);
	if (c->dig) dig_free(c->dig);
	if (c->dab) dab_free(c->dab);
	free(c->aud);
	free(c);
}

int sdr_alive(sdr_ctx *c) { return c && c->alive; }

extern int r82xx_vga_code;

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void gain_apply(sdr_ctx *c, int g)
{
	/* up to 49.6 dB: LNA + mixer; above that raise the IF VGA from 16.3 dB in ~3.5 dB steps */
	int extra = g > 496 ? g - 496 : 0;
	int code = 8 + (extra + 17) / 35;
	r82xx_vga_code = extra > 0 ? (code > 15 ? 15 : code) : -1;
	rtlsdr_set_tuner_gain_mode(c->dev, 1);
	rtlsdr_set_tuner_gain(c->dev, g > 496 ? 496 : g);
}

static const int agc_table[] = {0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254, 280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496};
#define AGC_MAX ((int)(sizeof agc_table / sizeof agc_table[0]) - 1)

/* "Automatic gain" = our own control, not the tuner's AGC. The R828D AGC sets the gain from the total
   RF power and lets the 8-bit ADC clip on strong local FM (measured: clipping on every FM station,
   3-6 dB worse quality on weak ones than a fixed gain, plus intermodulation "ghost" carriers).
   Here: the highest gain at which the ADC (practically) never touches its rails. Fast down, slow up. */
/* rail hits on HF are mostly isolated 1-2 sample impulses (local interference, hit 0/255 even at 20.7 dB
   gain); counting them walked the gain down to ~28 dB on 41 m and cost ~2 dB C/N. Real clipping shows as
   rails on consecutive samples and as high ADC power. Thresholds from the 41/31/25/49 m captures. */
static void agc_step(sdr_ctx *c)
{
	if (!c->agc_on || c->sweeping || !c->running) return;
	double now = now_s();
	if (now - c->agc_t < 0.2) return;
	c->agc_t = now;
	long n = c->agc_n, near = c->agc_near, run = c->agc_run;
	double pw = c->agc_pow;
	c->agc_n = 0; c->agc_near = 0; c->agc_run = 0; c->agc_pow = 0;
	if (n < 10000) return;
	double rms_db = 10 * log10(pw / (2.0 * n) / (127.5 * 127.5) + 1e-12);   /* ADC rms, dBFS per component */
	double fr = (double)near / n, fc = (double)run / n;
	int idx = c->agc_idx, step = 0;
	/* hard overload: fast, no confirmation */
	if (rms_db > -10.0 || fc > 1e-3 || fr > 3e-2) step = -3;
	/* soft: too little headroom; needs two windows in a row (ignores a single static crash) */
	else if (rms_db > -13.0 || fc > 2e-4 || fr > 1e-2) step = ++c->agc_hot >= 2 ? -1 : 0;
	else c->agc_hot = 0;
	if (step) c->agc_hot = 0;
	idx += step;
	if (idx < 0) idx = 0;
	if (idx != c->agc_idx) {
		c->agc_idx = idx;
		pthread_mutex_lock(&c->usb_lk);
		gain_apply(c, agc_table[idx]);
		pthread_mutex_unlock(&c->usb_lk);
	}
	/* still set-and-hold: never steps up while listening; agc_retune() restarts at the top */
}

/* new frequency: start again from the highest useful gain */
static void agc_retune(sdr_ctx *c)
{
	if (!c->agc_on) return;
	if (c->agc_idx != AGC_MAX) {
		c->agc_idx = AGC_MAX;
		pthread_mutex_lock(&c->usb_lk);
		gain_apply(c, agc_table[AGC_MAX]);
		pthread_mutex_unlock(&c->usb_lk);
	}
	c->agc_n = c->agc_near = 0; c->agc_run = 0; c->agc_pow = 0; c->agc_hot = 0;
}

void sdr_set_gain(sdr_ctx *c, int g)
{
	pthread_mutex_lock(&c->usb_lk);
	if (g < 0) {
		c->agc_on = 1; c->gain_req = -1;
		c->agc_idx = AGC_MAX;
		c->agc_n = c->agc_near = 0; c->agc_run = 0; c->agc_pow = 0; c->agc_hot = 0; c->agc_quiet = 0;
		gain_apply(c, agc_table[c->agc_idx]);
	} else {
		c->agc_on = 0;
		c->gain_req = g;
		gain_apply(c, g);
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
	c->iq_skip = FS / 25;                      /* 40 ms */
	int old_off = c->off;
	c->freq = f;
	c->off = c->mode == SDR_LTE ? 0 : default_off(f);   /* LTE: carrier at DC */
	if (c->mode == SDR_DAB) {
		/* new block: centred (no offset), forget the old ensemble, drop ~250 ms of queued old-block IQ */
		c->off = 0;
		c->iq_skip = DAB_FS / 4;
		c->dab_dls_seen = 0;
		if (c->dab) dab_reset(c->dab);
	}

	/* GSM, TETRA: new carrier = new decoder (TETRA keeps the old cell's scrambling code, frequency lock and
	   repeated-message filter otherwise, and a scan would miss or mislabel the next carrier) */
	if (c->off != old_off || c->mode == SDR_GSM || c->mode == SDR_TETRA) c->reconfig = 1;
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
	agc_retune(c);
	/* the audio queue is not flushed: the old station plays out and the new one follows without a gap.
	   A re-tune leaves ~55 ms without new audio (tuner I2C + stale IQ dropped + filter fill); that is
	   bridged with the last 60 ms of the old audio played back mirrored (continuous at the join, no
	   silence), so the queue does not lose that time on every station change */
	pthread_mutex_lock(&c->a_lk);
	{
		int n = AR * 6 / 100;
		if (c->a_fill + n < AUD_FRAMES) {
			int src = c->a_wr;
			for (int i = 0; i < n; i++) {
				src = (src - 1 + AUD_FRAMES) % AUD_FRAMES;
				c->aud[c->a_wr * 2] = c->aud[src * 2];
				c->aud[c->a_wr * 2 + 1] = c->aud[src * 2 + 1];
				c->a_wr = (c->a_wr + 1) % AUD_FRAMES;
				c->a_fill++;
			}
		}
	}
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
	int lte_chg = (mode == SDR_LTE) != (c->mode == SDR_LTE);
	if (lte_chg) c->off = mode == SDR_LTE ? 0 : default_off(c->freq);   /* LTE tunes the carrier to DC */
	c->mode = mode;
	c->bw = bw > 0 ? bw : default_bw(mode);
	c->reconfig = 1;
	pthread_mutex_unlock(&c->lk);
	if (!ratechg && lte_chg) hw_tune(c);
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

int sdr_lte_cells(sdr_ctx *c, lte_cell *out, int max)
{
	pthread_mutex_lock(&c->lk);
	int n = c->lte && c->mode == SDR_LTE ? lte_cells(c->lte, out, max) : 0;
	pthread_mutex_unlock(&c->lk);
	return n;
}

int sdr_dab_status(sdr_ctx *c, dab_status *s)
{
	int ok = 0;
	pthread_mutex_lock(&c->lk);
	if (c->mode == SDR_DAB && c->dab) { dab_get_status(c->dab, s); ok = 1; }
	else memset(s, 0, sizeof *s);
	pthread_mutex_unlock(&c->lk);
	return ok;
}

int sdr_dab_services(sdr_ctx *c, dab_service *out, int max)
{
	int n = 0;
	pthread_mutex_lock(&c->lk);
	if (c->mode == SDR_DAB && c->dab) n = dab_get_services(c->dab, out, max, 0);
	pthread_mutex_unlock(&c->lk);
	return n;
}

void sdr_dab_select(sdr_ctx *c, uint32_t sid)
{
	pthread_mutex_lock(&c->lk);
	c->dab_sel = sid;
	if (c->dab) dab_select_service(c->dab, sid);
	pthread_mutex_unlock(&c->lk);
}

uint32_t sdr_mode_home_freq(int mode)
{
	if (mode == SDR_ADSB) return 1090000000u;
	if (mode == SDR_GSM) return 0u;            /* no fixed channel: scan (sdr_scan_gsm) or tune a BCCH carrier */
	if (mode == SDR_AIS) return 162000000u;   /* midpoint of 161.975 / 162.025 */
	if (mode == SDR_ACARS) return 131525000u;  /* EU primary ACARS channel */
	if (mode == SDR_APRS) return 144800000u;   /* EU APRS */
	if (mode == SDR_ISM) return 433920000u;    /* 433 MHz ISM centre */
	if (mode == SDR_TETRA) return 390000000u;  /* European emergency TETRA band 380-400 MHz */
	if (mode == SDR_LRPT) return 137900000u;   /* Meteor-M N2-4 LRPT */
	if (mode == SDR_DMR) return 445500000u;
	if (mode == SDR_SONDE) return 403000000u;  /* radiosondes 400-406 MHz */
	if (mode == SDR_LTE) return 806000000u;    /* LTE band 20 carrier (EARFCN 6300, verified in Vilnius) */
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
void sdr_set_fm_hiss(sdr_ctx *c, int level) { pthread_mutex_lock(&c->lk); c->fm_hiss = level < 0 ? 0 : level > 2 ? 2 : level; pthread_mutex_unlock(&c->lk); }
double sdr_fm_quality(sdr_ctx *c) { return c->qa; }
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
	agc_step(c);
	pthread_mutex_lock(&c->lk);
	s->level_db = c->level_db;
	s->snr_db = c->spec_valid ? c->snr_db : 0;
	s->noise_db = c->noise_db;
	s->stereo = c->mode == SDR_WFM && c->stereo_on && fabs(c->pilot_i) > 0.015;
	s->squelch_open = c->squelch <= 0 || c->snr_db >= c->squelch;
	s->overload = c->overload;
	s->gain_db = c->agc_on ? agc_table[c->agc_idx] / 10.0 : -1;
	s->freq = c->freq;
	s->mode = c->mode;
	s->fm_bw = c->fm_bw_cur;
	if (c->mode == SDR_DAB && c->dab) {
		dab_status ds;
		dab_get_status(c->dab, &ds);
		s->level_db = ds.level_db;
		s->snr_db = ds.sync ? ds.snr_db : 0;
		s->offset_khz = ds.freq_offset_hz / 1000.0;
		s->stereo = ds.audio_frames > 0;
	}
	if (c->mode == SDR_WFM) {
		s->multipath = fmin(100, mp_excess(c) * 100 * 2);       /* scaled so a clean carrier reads ~0, heavy multipath ~100 */
		s->usn = c->mpx_p > 1e-9 ? fmin(100, 100 * sqrt(c->usn_p / c->mpx_p) * 3) : 0;
		s->offset_khz = c->mpx_dc * 75.0;
		s->audio_q = c->qa;
		s->stereo_pct = s->stereo ? c->blend * 100 : 0;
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




/* One sweep pass. offset_frac shifts every hop centre by that fraction of a hop, so receiver-made
   spurs (fixed relative to the tuner LO) land on different frequencies in different passes. */
static void sweep_pass(sdr_ctx *c, double start, double stop, int nfft, float *o, int nbins, double offset_frac,
	volatile int *cancel, sdr_progress_cb cb, void *user, double prog0, double prog1)
{
	double bw = (double)FS / nfft;
	int keep = nfft * 3 / 4; /* central 75 % of each hop */
	double hop = keep * bw;
	int navg = 16;
	unsigned char *buf = malloc((size_t)nfft * 2 * (navg + 1) + 16384);
	cf *x = malloc(sizeof(cf) * nfft);
	float *acc = malloc(sizeof(float) * nfft);
	float *pass = malloc(sizeof(float) * (size_t)nbins);
	for (int i = 0; i < nbins; i++) pass[i] = -150;
	int h0 = offset_frac > 0 ? -1 : 0;
	int hops = (int)ceil((stop - start) / hop);
	for (int h = h0; h < hops && !(cancel && *cancel); h++) {
		double center = start + h * hop + hop / 2 + offset_frac * hop;
		if (center < 100000) center = 100000;
		pthread_mutex_lock(&c->usb_lk);
		set_lo(c, (uint32_t)center);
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
			pass[ob] = 10 * log10f(p);
		}
		if (cb) cb(prog0 + (prog1 - prog0) * (double)(h - h0 + 1) / (hops - h0), user);
	}
	/* combine: first pass fills, later passes keep the minimum (a real signal is in every pass) */
	for (int i = 0; i < nbins; i++) {
		if (pass[i] <= -149) continue;
		if (o[i] <= -149 || pass[i] < o[i]) o[i] = pass[i];
	}
	free(buf); free(x); free(acc); free(pass);
}

int sdr_scan_gsm(sdr_ctx *c, sdr_gsm_hit *out, int max_out, volatile int *cancel, sdr_progress_cb cb, void *user)
{
	uint32_t centres[64];
	int nc = gsm_scan_plan(centres, 64), n = 0;
	int want = 2 * (GSM_FS / 4);                          /* 0.25 s per LO position: ~5 FCCH periods */
	unsigned char *buf = malloc((size_t)want + 16384);
	if (!buf) return 0;
	c->sweeping = 1;
	stop_rx(c);
	pthread_mutex_lock(&c->usb_lk);
	if (c->dev_fs != GSM_FS) rtlsdr_set_sample_rate(c->dev, GSM_FS);
	pthread_mutex_unlock(&c->usb_lk);
	for (int k = 0; k < nc && !(cancel && *cancel); k++) {
		pthread_mutex_lock(&c->usb_lk);
		set_lo(c, centres[k]);
		pthread_mutex_unlock(&c->usb_lk);
		rtlsdr_reset_buffer(c->dev);
		int n_read, got = 0;
		rtlsdr_read_sync(c->dev, buf, 16384, &n_read);   /* settle */
		while (got < want) {
			int chunk = ((want - got) + 511) & ~511;
			if (rtlsdr_read_sync(c->dev, buf + got, chunk, &n_read) < 0 || n_read <= 0) break;
			got += n_read;
		}
		gsm_carrier cs[8];
		int m = gsm_scan_block(buf, got < want ? got : want, centres[k], cs, 8);
		for (int i = 0; i < m && n < max_out; i++) {
			int dup = 0;
			for (int j = 0; j < n; j++) if (out[j].arfcn == cs[i].arfcn) { dup = 1; if (cs[i].level_dbfs > out[j].level_db) out[j].level_db = cs[i].level_dbfs; }
			if (dup) continue;
			out[n].arfcn = cs[i].arfcn; out[n].freq = cs[i].freq_hz; out[n].level_db = cs[i].level_dbfs; out[n].bursts = cs[i].fcch_bursts;
			n++;
		}
		if (cb) cb((double)(k + 1) / nc, user);
	}
	free(buf);
	/* restore receiver */
	pthread_mutex_lock(&c->usb_lk);
	if (c->dev_fs != GSM_FS) rtlsdr_set_sample_rate(c->dev, (uint32_t)c->dev_fs);
	pthread_mutex_unlock(&c->usb_lk);
	pthread_mutex_lock(&c->lk);
	c->reconfig = 1;
	pthread_mutex_unlock(&c->lk);
	hw_tune(c);
	c->sweeping = 0;
	start_rx(c);
	return n;
}

int sdr_sweep(sdr_ctx *c, double start, double stop, double res, float **out, double *first, double *binhz,
	volatile int *cancel, sdr_progress_cb cb, void *user)
{
	int nfft = 512;
	while (nfft < 8192 && (double)FS / nfft > res) nfft <<= 1;
	double bw = (double)FS / nfft;
	int nbins = (int)ceil((stop - start) / bw);
	if (nbins < 1) return 0;
	float *o = malloc(sizeof(float) * (size_t)nbins);
	for (int i = 0; i < nbins; i++) o[i] = -150;
	c->sweeping = 1;
	stop_rx(c);
	/* spans up to 32 MHz (band scans, seek, decoder scans) get a second pass with shifted LO positions:
	   min-hold of the two removes the receiver's own spurs and images ("ghost carriers"). The full
	   24-1766 MHz sweep keeps one pass for speed. */
	int two = c->sweep_passes != 1 && (stop - start) <= 32e6;
	sweep_pass(c, start, stop, nfft, o, nbins, 0, cancel, cb, user, 0, two ? 0.5 : 1);
	if (two && !(cancel && *cancel)) sweep_pass(c, start, stop, nfft, o, nbins, 0.37, cancel, cb, user, 0.5, 1);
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
