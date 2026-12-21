/*
 * gsm - GSM-900 downlink cell scanner (broadcast identity only). GPL-3.0-or-later
 * Written from the 3GPP specifications (TS 45.002, 45.003, 45.004, 44.018); no third-party
 * decoder code.
 *
 * Chain (4 samples per bit at 1.083333 MS/s, TS0 of the BCCH carrier only):
 *   FCCH search: sliding phase-increment average over one burst (568 samples). The FCCH is an
 *     all-zero burst = a pure tone at +1/4 of the bit rate (+67.708 kHz); its exact frequency
 *     gives the tuner offset, its position the TDMA frame timing.
 *   SCH (next frame): GMSK seen as offset BPSK (Laurent main pulse): symbol n = j^n (2b-1). The
 *     channel (pulse + multipath, 20 taps) is estimated by correlating the known training bits,
 *     then a matched filter + Ungerboeck max-log BCJR (16 states, 4 symbols of memory) gives
 *     soft bits; rate-1/2 K=5 convolutional decoding; CRC-10. -> BSIC, frame number.
 *   BCCH (frames 2-5 of the 51-multiframe): 4 normal bursts (training sequence = BCC), CS-1
 *     de-interleaving, convolutional decoding, Fire code check -> System Information.
 * Everything else on the carrier (paging, access grants, dedicated channels) is never even
 * demodulated: the scheduler only looks at frames 0-5, 10, 11, 20, 21, 30, 31, 40, 41.
 */
#include "gsm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <complex.h>
#include <time.h>

typedef float complex cf;

#define OSR 4
#define FRAME 5000                /* samples per TDMA frame (1250 bits) */
#define RING (1 << 16)            /* sample history, > 12 frames */
#define FW 568                    /* FCCH detector window: 142 bits */
#define NT 20                     /* channel taps (5 symbols) */
#define MEM 4                     /* equaliser memory in symbols */
#define NB 148                    /* bits per burst (without guard) */
#define HYPER 2715648L            /* frame number period */
#ifndef CF_N
#define CF_N 64
#endif
#ifndef CF_FC
#define CF_FC 90000.0
#endif
/* channel filter: CF_N taps, cut-off CF_FC Hz (Blackman windowed sinc) */
#define CANDN 512                 /* samples watched after an FCCH trigger (the full ramp is ~600) */

enum { ST_SEARCH, ST_WAIT_SCH, ST_LOCKED };

/* TS 45.002 5.2.3: training sequences (normal burst, TSC 0..7) and the extended SCH sequence */
static const uint8_t TSC[8][26] = {
	{0,0,1,0,0,1,0,1,1,1,0,0,0,0,1,0,0,0,1,0,0,1,0,1,1,1}, {0,0,1,0,1,1,0,1,1,1,0,1,1,1,1,0,0,0,1,0,1,1,0,1,1,1},
	{0,1,0,0,0,0,1,1,1,0,1,1,1,0,1,0,0,1,0,0,0,0,1,1,1,0}, {0,1,0,0,0,1,1,1,1,0,1,1,0,1,0,0,0,1,0,0,0,1,1,1,1,0},
	{0,0,0,1,1,0,1,0,1,1,1,0,0,1,0,0,0,0,0,1,1,0,1,0,1,1}, {0,1,0,0,1,1,1,0,1,0,1,1,0,0,0,0,0,1,0,0,1,1,1,0,1,0},
	{1,0,1,0,0,1,1,1,1,1,0,1,1,0,0,0,1,0,1,0,0,1,1,1,1,1}, {1,1,1,0,1,1,1,1,0,0,0,1,0,0,1,0,1,1,1,0,1,1,1,1,0,0}};
static const uint8_t SCH_TS[64] = {
	1,0,1,1,1,0,0,1,0,1,1,0,0,0,1,0,0,0,0,0,0,1,0,0,0,0,0,0,1,1,1,1,
	0,0,1,0,1,1,0,1,0,1,0,0,0,1,0,1,0,1,1,1,0,1,1,0,0,0,0,1,1,0,1,1};

struct gsm {
	uint32_t freq;
	int arfcn;
	cf mix, mix_step;             /* shift from the tuned frequency to the channel centre */
	float cf_h[CF_N];             /* channel low-pass */
	float cf_re[2 * CF_N], cf_im[2 * CF_N]; int cf_pos;
	int half;                     /* odd leftover byte */
	unsigned char half_b;
	cf ring[RING];
	long long total;              /* samples received */
	int state;
	double cfo;                   /* Hz, applied when bursts are fetched */
	/* FCCH search */
	cf fs_sum; double fp_sum; int fs_fill;
	int cand; float cand_r[CANDN]; long long cand_k0; cf cand_s[CANDN];
	long long fcch_b;             /* FCCH burst start (abs sample) */
	long long next_fs_recalc;
	/* lock */
	long long sync_pos; long sync_fn;  /* burst start of TS0 in frame sync_fn (frame counter, not wrapped) */
	long next_fn;
	int sch_miss, fn_mismatch; long mismatch_fn; long long mismatch_pos;
	float blk[4][116]; int blk_ok[4];
	/* cell */
	gsm_cell cell;
	int have_cell;
	uint8_t nb_bits[128];         /* neighbour ARFCN bitmap, 1024 bits */
	uint8_t ca_bits[128];
	float lvl_acc, snr_acc; int lvl_n;
	double last_emit; int dirty;
	char last_text[192];
	double lock_t;
	/* work */
	float alpha[NB + 1][16];
};

/* ---------------------------------------------------------------- helpers */

uint32_t gsm_arfcn_to_hz(int a)
{
	if (a >= 1 && a <= 124) return 935000000u + 200000u * (uint32_t)a;
	if (a == 0) return 935000000u;
	if (a >= 975 && a <= 1023) return 925200000u + 200000u * (uint32_t)(a - 975);
	if (a >= 955 && a <= 974) return 921200000u + 200000u * (uint32_t)(a - 955);    /* R-GSM: railway GSM-R */
	if (a >= 512 && a <= 885) return 1805200000u + 200000u * (uint32_t)(a - 512);   /* DCS-1800 (neighbour lists) */
	return 0;
}

int gsm_hz_to_arfcn(uint32_t hz)
{
	if (hz < 921100000u || hz > 959900000u) return -1;
	long k = lround(((double)hz - 921200000.0) / 200000.0);   /* 0 = ARFCN 955 (R-GSM) */
	if (k < 0) k = 0;
	if (k > 193) k = 193;
	return k <= 19 ? (int)(955 + k) : k <= 68 ? (int)(975 + k - 20) : (int)(k - 69);
}

int gsm_scan_plan(uint32_t *c, int max)
{
	/* channels 921.2 ... 959.8 MHz = 194 channels (921-925: railway GSM-R); 5 per LO position (+-400 kHz) */
	int n = 0;
	for (int k = 2; k < 194 + 2 && n < max; k += 5) c[n++] = 921200000u + 200000u * (uint32_t)k;
	return n;
}

static double now_s(void) { return (double)time(NULL); }
#ifdef GSM_DEBUG
#define DBG(...) fprintf(stderr, __VA_ARGS__)
#else
#define DBG(...) do { } while (0)
#endif

static inline cf ring_at(const gsm *g, long long k) { return g->ring[k & (RING - 1)]; }

/* local copy of samples [p, p+n) with the carrier offset removed */
static void fetch(const gsm *g, long long p, int n, cf *out)
{
	double w = -2 * M_PI * g->cfo / GSM_FS;
	cf rot = cexpf((float)(w * (double)(p & 0xffffff)) * I), step = cexpf((float)w * I);
	for (int i = 0; i < n; i++) {
		out[i] = ring_at(g, p + i) * rot;
		rot *= step;
		if ((i & 255) == 255) rot /= cabsf(rot);
	}
}

/* ---------------------------------------------------------------- burst equaliser */

static inline cf jpow(int m) { static const cf t[4] = {1, I, -1, -I}; return t[m & 3]; }

/*
 * r[]: local samples; nb = nominal burst start (bit 0) in r; srch: +-samples to look for the
 * training. Training bits tb[0..tn-1] sit at burst bits tfirst..; the channel is estimated from
 * the subset eoff..eoff+elen-1. Output: soft[148] (LLR, > 0 = bit 1), *bpos (burst start in r),
 * *snr (linear), *pwr (mean |r|^2). Returns the number of training bits that match.
 */
static int demod(gsm *g, const cf *r, int rlen, int nb, int srch, const uint8_t *tb, int tfirst, int tn,
	int eoff, int elen, float *soft, int *bpos, float *snr, float *pwr)
{
	int nref = tfirst + eoff;
	cf ref[64];
	for (int i = 0; i < elen; i++) ref[i] = conjf(jpow(i) * (tb[eoff + i] ? 1.0f : -1.0f)) / (float)elen;
	int lo = nb + OSR * nref - srch, hi = nb + OSR * nref + srch;
	if (lo < 0) lo = 0;
	if (hi + NT + OSR * elen >= rlen) hi = rlen - NT - OSR * elen - 1;
	if (hi < lo) return 0;
	int nc = hi - lo + NT;
	cf c[256]; float e[256];
	if (nc > 256) return 0;
	for (int s = 0; s < nc; s++) {
		cf acc = 0;
		const cf *p = r + lo + s;
		for (int i = 0; i < elen; i++) acc += ref[i] * p[OSR * i];
		c[s] = acc; e[s] = crealf(acc * conjf(acc));
	}
	float best = -1, run = 0; int bs = 0;
	for (int t = 0; t < NT; t++) run += e[t];
	for (int s = 0; s + NT <= nc; s++) {
		if (s) run += e[s + NT - 1] - e[s - 1];
		if (run > best) { best = run; bs = s; }
	}
	cf h[NT]; float eh = 0;
	for (int t = 0; t < NT; t++) { h[t] = c[bs + t]; eh += crealf(h[t] * conjf(h[t])); }
	int B = lo + bs - OSR * nref;          /* burst bit 0 starts its pulse window here */
	*bpos = B;
	/* matched filter, autocorrelation at symbol lags */
	float x[NB]; double pt = 0; int npt = 0;
	for (int n = 0; n < NB; n++) {
		cf acc = 0;
		int b0 = B + OSR * n;
		for (int t = 0; t < NT; t++) {
			int idx = b0 + t;
			if (idx >= 0 && idx < rlen) acc += conjf(h[t]) * r[idx];
		}
		x[n] = crealf(jpow(-(n - nref)) * acc);
		for (int q = 0; q < OSR; q++) { int idx = b0 + 2 * OSR + q; if (idx >= 0 && idx < rlen) { pt += crealf(r[idx] * conjf(r[idx])); npt++; } }
	}
	float gk[MEM + 1];
	for (int k = 1; k <= MEM; k++) {
		cf acc = 0;
		for (int t = OSR * k; t < NT; t++) acc += h[t] * conjf(h[t - OSR * k]);
		gk[k] = crealf(jpow(-k) * acc);
	}
	/* noise: total power minus the fitted signal power (one symbol every OSR samples) */
	float ps = eh / OSR, ptot = npt ? (float)(pt / npt) : 0, pn = ptot - ps;
	if (pn < ptot * 0.003f) pn = ptot * 0.003f;
	if (pn <= 0) pn = 1e-9f;
	*snr = ps / pn; *pwr = ptot;
	/* max-log BCJR over c_n = 2b-1; state bit k-1 = c_{n-k} */
	float isi[16];
	for (int s = 0; s < 16; s++) {
		float a = 0;
		for (int k = 1; k <= MEM; k++) a += (((s >> (k - 1)) & 1) ? 1.0f : -1.0f) * gk[k];
		isi[s] = a;
	}
	float (*al)[16] = g->alpha;
	for (int s = 0; s < 16; s++) al[0][s] = 0;
	for (int n = 0; n < NB; n++) {
		float nx[16];
		for (int s = 0; s < 16; s++) nx[s] = -1e30f;
		for (int s = 0; s < 16; s++) {
			float m = x[n] - isi[s];
			int n0 = (s << 1) & 15, n1 = n0 | 1;
			float v0 = al[n][s] - m, v1 = al[n][s] + m;
			if (v0 > nx[n0]) nx[n0] = v0;
			if (v1 > nx[n1]) nx[n1] = v1;
		}
		float mx = nx[0];
		for (int s = 1; s < 16; s++) if (nx[s] > mx) mx = nx[s];
		for (int s = 0; s < 16; s++) al[n + 1][s] = nx[s] - mx;
	}
	float be[16], scale = 2.0f / pn;
	for (int s = 0; s < 16; s++) be[s] = 0;
	for (int n = NB - 1; n >= 0; n--) {
		float l1 = -1e30f, l0 = -1e30f, nb2[16];
		for (int s = 0; s < 16; s++) {
			float m = x[n] - isi[s];
			int n0 = (s << 1) & 15, n1 = n0 | 1;
			float v0 = -m + be[n0], v1 = m + be[n1];
			if (al[n][s] + v1 > l1) l1 = al[n][s] + v1;
			if (al[n][s] + v0 > l0) l0 = al[n][s] + v0;
			nb2[s] = v0 > v1 ? v0 : v1;
		}
		float mx = nb2[0];
		for (int s = 1; s < 16; s++) if (nb2[s] > mx) mx = nb2[s];
		for (int s = 0; s < 16; s++) be[s] = nb2[s] - mx;
		float l = (l1 - l0) * scale;
		soft[n] = l > 50 ? 50 : l < -50 ? -50 : l;
	}
	int match = 0;
	for (int i = 0; i < tn; i++) match += (soft[tfirst + i] > 0) == (tb[i] != 0);
	return match;
}

/* ---------------------------------------------------------------- channel coding (TS 45.003) */

/* rate 1/2, K=5: G0 = 1 + D3 + D4, G1 = 1 + D + D3 + D4. llr > 0 = coded bit 1. Ends in state 0. */
static void conv_decode(const float *llr, int nbits, uint8_t *out)
{
	static const uint8_t par[32] = {0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0,1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1};
	float m[16], nm[16];
	uint8_t bk[228][16];
	if (nbits > 228) { memset(out, 0, (size_t)nbits); return; }
	for (int s = 0; s < 16; s++) m[s] = s ? -1e30f : 0;
	for (int k = 0; k < nbits; k++) {
		for (int s = 0; s < 16; s++) nm[s] = -1e30f;
		for (int s = 0; s < 16; s++) {
			if (m[s] < -1e29f) continue;
			for (int b = 0; b < 2; b++) {
				int reg = b << 4 | s;     /* bit4 = u(k), bit3 = u(k-1) ... bit0 = u(k-4) */
				int o0 = par[reg & 0x13], o1 = par[reg & 0x1B];
				float v = m[s] + (o0 ? llr[2 * k] : -llr[2 * k]) + (o1 ? llr[2 * k + 1] : -llr[2 * k + 1]);
				int ns = (s >> 1) | (b << 3);
				if (v > nm[ns]) { nm[ns] = v; bk[k][ns] = (uint8_t)s; }
			}
		}
		memcpy(m, nm, sizeof m);
	}
	int s = 0;
	for (int k = nbits - 1; k >= 0; k--) { out[k] = (s >> 3) & 1; s = bk[k][s]; }
}

/* polynomial division over GF(2), first bit = highest power. The parity bits are sent inverted,
   so a good codeword leaves the remainder all ones. */
static int parity_ok(const uint8_t *b, int n, uint64_t poly, int deg)
{
	uint64_t reg = 0, top = 1ull << deg, mask = top - 1;
	for (int i = 0; i < n; i++) {
		reg = (reg << 1) | b[i];
		if (reg & top) reg ^= poly;
	}
	return (reg & mask) == mask;
}

/* ---------------------------------------------------------------- frequency lists (TS 44.018 10.5.2.13) */

static unsigned getbits(const uint8_t *p, int len, int *pos, int n, int *ok)
{
	unsigned v = 0;
	for (int i = 0; i < n; i++) {
		int bp = *pos + i;
		if (bp >= len * 8) { *ok = 0; return 0; }
		v = (v << 1) | ((p[bp >> 3] >> (7 - (bp & 7))) & 1);
	}
	*pos += n;
	return v;
}

static void bm_set(uint8_t *bm, int a) { if (a >= 0 && a < 1024) bm[a >> 3] |= (uint8_t)(1 << (a & 7)); }

/* range formats: Annex J tree decoding; R = 1024, 512, 256 or 128 */
static void range_decode(const uint8_t *ie, int len, int pos, int R, int orig, int f0, uint8_t *bm)
{
	int W[65], nw = 0, ok = 1, r = 0;
	while ((1 << r) < R) r++;
	for (int k = 1; k <= 64; k++) {
		int lg = 0;
		while ((2 << lg) <= k) lg++;
		int width = r - lg;
		if (width <= 0) break;
		int w = (int)getbits(ie, len, &pos, width, &ok);
		if (!ok || w == 0) break;
		W[k] = w; nw = k;
	}
	if (R == 1024) { if (f0) bm_set(bm, 0); }
	else bm_set(bm, orig);
	for (int k = 1; k <= nw; k++) {
		int index = k, j = 1;
		while (2 * j <= index) j *= 2;
		int n = W[index];
		while (index > 1) {
			int m = (2 * R - 1) / j;
			if (2 * index < 3 * j) { index -= j / 2; n = (((n + W[index] - R / j - 1) % m) + m) % m + 1; }
			else { index -= j; n = (((n + W[index] - 1) % m) + m) % m + 1; }
			j /= 2;
		}
		bm_set(bm, R == 1024 ? n : (orig + n) % 1024);
	}
}

/* 16-octet frequency list IE (Cell Channel Description / Neighbour Cell Description) -> bitmap */
static int freq_list(const uint8_t *ie, uint8_t *bm)
{
	int fmt = ie[0] >> 6, ok = 1;
	if (fmt == 0) {                       /* bit map 0: ARFCN 124 .. 1 */
		for (int a = 1; a <= 124; a++) {
			int bit = 124 - a;            /* 0 = octet 1 bit 4 */
			int bp = bit + 4;
			if ((ie[bp >> 3] >> (7 - (bp & 7))) & 1) bm_set(bm, a);
		}
		return 1;
	}
	if (fmt != 2) return 0;
	if (!(ie[0] & 0x08)) {               /* range 1024 */
		int pos = 6;
		range_decode(ie, 16, pos, 1024, 0, (ie[0] >> 2) & 1, bm);
		return 1;
	}
	int sub = (ie[0] >> 1) & 3, pos = 7;
	int orig = (int)getbits(ie, 16, &pos, 10, &ok);
	if (!ok) return 0;
	if (sub == 3) {                       /* variable bit map */
		bm_set(bm, orig);
		for (int i = 1; pos < 128; i++) {
			int b = (int)getbits(ie, 16, &pos, 1, &ok);
			if (!ok) break;
			if (b) bm_set(bm, (orig + i) % 1024);
		}
		return 1;
	}
	range_decode(ie, 16, pos, sub == 0 ? 512 : sub == 1 ? 256 : 128, orig, 0, bm);
	return 1;
}

static int bm_list(const uint8_t *bm, uint16_t *out, int max)
{
	int n = 0;
	/* GSM-900 order: E-GSM 975..1023 first, then 0..1023 rest */
	for (int a = 975; a < 1024; a++) if (bm[a >> 3] >> (a & 7) & 1) { if (n < max) out[n] = (uint16_t)a; n++; }
	for (int a = 0; a < 975; a++) if (bm[a >> 3] >> (a & 7) & 1) { if (n < max) out[n] = (uint16_t)a; n++; }
	return n;
}

/* ---------------------------------------------------------------- System Information (TS 44.018 9.1.31-9.1.43) */

static void lai(gsm_cell *c, const uint8_t *o, int *chg)
{
	int d1 = o[0] & 15, d2 = o[0] >> 4, d3 = o[1] & 15, m3 = o[1] >> 4, m1 = o[2] & 15, m2 = o[2] >> 4;
	if (d1 > 9 || d2 > 9 || d3 > 9 || m1 > 9 || m2 > 9) return;
	int mcc = d1 * 100 + d2 * 10 + d3, mnc, nd;
	if (m3 == 15) { mnc = m1 * 10 + m2; nd = 2; }
	else if (m3 <= 9) { mnc = m1 * 100 + m2 * 10 + m3; nd = 3; }
	else return;
	int lac = o[3] << 8 | o[4];
	if (c->mcc != mcc || c->mnc != mnc || c->lac != lac || c->mnc_digits != nd) *chg = 1;
	c->mcc = mcc; c->mnc = mnc; c->lac = lac; c->mnc_digits = nd;
}

static void rach(gsm_cell *c, const uint8_t *o, int *chg)
{
	int barred = (o[0] >> 1) & 1, reest = !(o[0] & 1), ec = !((o[1] >> 2) & 1);
	if (c->barred != barred || c->reest_allowed != reest || c->emergency_allowed != ec) *chg = 1;
	c->barred = barred; c->reest_allowed = reest; c->emergency_allowed = ec;
}

static void cell_sel(gsm_cell *c, const uint8_t *o, int *chg)
{
	int txp = o[0] & 31, rx = -110 + (o[1] & 63);
	if (c->ms_txpwr_max != txp || c->rxlev_min_dbm != rx) *chg = 1;
	c->ms_txpwr_max = txp; c->rxlev_min_dbm = rx;
}

static void parse_si(gsm *g, const uint8_t *o)
{
	gsm_cell *c = &g->cell;
	if ((o[0] & 3) != 1 || (o[1] & 15) != 6) return;   /* L2 pseudo length, RR protocol */
	int mt = o[2], chg = 0;
	unsigned bit = 0;
	switch (mt) {
	case 0x19:                                       /* SI1: cell allocation + RACH */
		bit = 1;
		{ uint8_t bm[128] = {0}; if (freq_list(o + 3, bm) && memcmp(bm, g->ca_bits, 128)) { memcpy(g->ca_bits, bm, 128); chg = 1; } }
		rach(c, o + 19, &chg);
		break;
	case 0x1a: case 0x02: case 0x03: {              /* SI2 / SI2bis / SI2ter: neighbour cells */
		bit = mt == 0x1a ? 2 : mt == 0x02 ? 4 : 8;
		uint8_t bm[128];
		memcpy(bm, g->nb_bits, 128);
		freq_list(o + 3, bm);
		if (memcmp(bm, g->nb_bits, 128)) { memcpy(g->nb_bits, bm, 128); chg = 1; }
		if (mt == 0x1a) {
			if (c->ncc_permitted != o[19]) chg = 1;
			c->ncc_permitted = o[19];
			rach(c, o + 20, &chg);
		}
		break;
	}
	case 0x1b: {                                     /* SI3 */
		bit = 16;
		int ci = o[3] << 8 | o[4];
		if (c->ci != ci) chg = 1;
		c->ci = ci;
		lai(c, o + 5, &chg);
		int att = (o[10] >> 6) & 1, agb = (o[10] >> 3) & 7, ccch = o[10] & 7, pa = (o[11] & 7) + 2, t3212 = o[12] * 6;
		int pwrc = (o[13] >> 6) & 1, dtx = (o[13] >> 4) & 3, rlt = ((o[13] & 15) + 1) * 4;
		if (c->att != att || c->t3212_min != t3212 || c->dtx != dtx || c->pwrc != pwrc || c->radio_link_timeout != rlt) chg = 1;
		c->att = att; c->bs_ag_blks_res = agb; c->ccch_conf = ccch; c->bs_pa_mfrms = pa; c->t3212_min = t3212;
		c->pwrc = pwrc; c->dtx = dtx; c->radio_link_timeout = rlt;
		cell_sel(c, o + 14, &chg);
		rach(c, o + 16, &chg);
		break;
	}
	case 0x1c:                                       /* SI4 */
		bit = 32;
		lai(c, o + 3, &chg);
		cell_sel(c, o + 8, &chg);
		rach(c, o + 10, &chg);
		break;
	case 0x00: bit = 64; if (!c->gprs) chg = 1; c->gprs = 1; break;   /* SI13: packet data offered */
	case 0x07: bit = 128; if (!c->si2q) chg = 1; c->si2q = 1; break;  /* SI2quater: contents not decoded */
	default: return;
	}
	if (!(c->si_seen & bit)) chg = 1;
	c->si_seen |= bit;
	if (chg) {
		c->n_neigh = bm_list(g->nb_bits, c->neigh, 64);
		c->n_cell_alloc = bm_list(g->ca_bits, c->cell_alloc, 64);
		if (c->n_neigh > 64) c->n_neigh = 64;
		if (c->n_cell_alloc > 64) c->n_cell_alloc = 64;
		g->dirty = 1;
	}
}

/* ---------------------------------------------------------------- cell report */

static void cell_reset(gsm *g)
{
	gsm_cell *c = &g->cell;
	unsigned so = c->sch_ok, sb = c->sch_bad, bo = c->bcch_ok, bb = c->bcch_bad, sy = c->syncs;
	memset(c, 0, sizeof *c);
	c->sch_ok = so; c->sch_bad = sb; c->bcch_ok = bo; c->bcch_bad = bb; c->syncs = sy;
	c->arfcn = g->arfcn; c->freq_hz = gsm_arfcn_to_hz(g->arfcn);
	c->bsic = -1; c->fn = -1; c->mcc = c->mnc = c->lac = c->ci = -1; c->mnc_digits = 2;
	c->barred = c->reest_allowed = c->emergency_allowed = c->att = c->dtx = c->pwrc = -1;
	c->rxlev_min_dbm = c->ms_txpwr_max = c->t3212_min = c->radio_link_timeout = -1;
	c->ccch_conf = c->bs_ag_blks_res = c->bs_pa_mfrms = c->ncc_permitted = -1;
	memset(g->nb_bits, 0, sizeof g->nb_bits);
	memset(g->ca_bits, 0, sizeof g->ca_bits);
	g->have_cell = 0; g->dirty = 0; g->lvl_n = 0; g->lvl_acc = g->snr_acc = 0;
	g->last_text[0] = 0; g->last_emit = 0;
}

static void emit_cell(gsm *g, gsm_emit emit, void *user, int force)
{
	gsm_cell *c = &g->cell;
	if (!emit || c->bsic < 0) return;
	double t = (double)g->total / GSM_FS;   /* stream time: throttling also works on recordings */
	int ident = c->mcc >= 0;
	/* before the identity is known, report the bare carrier only after a few seconds of lock */
	if (!ident && t - g->lock_t < 4) return;
	if (!force && !g->dirty && t - g->last_emit < 60) return;   /* unchanged: refresh once a minute */
	if (!force && g->dirty && t - g->last_emit < 1 && g->last_emit > 0) return;
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = now_s(); it.kind = SDR_IT_CELL;
	it.id = (uint32_t)c->arfcn | (uint32_t)c->bsic << 16;
	it.flags = ident ? 2 : 0;
	it.v1 = c->level_dbfs; it.v2 = c->snr_db; it.v3 = (double)c->freq_hz;
	if (ident) snprintf(it.title, sizeof it.title, "%03d-%0*d LAC %d%s", c->mcc, c->mnc_digits, c->mnc, c->lac, c->ci >= 0 ? "" : "");
	else snprintf(it.title, sizeof it.title, "ARFCN %d BSIC %d", c->arfcn, c->bsic);
	if (ident && c->ci >= 0) {
		size_t l = strlen(it.title);
		snprintf(it.title + l, sizeof it.title - l, " CI %d", c->ci);
	}
	int fl = 0;
	if (c->barred == 1) fl |= 1;
	if (c->reest_allowed == 1) fl |= 2;
	if (c->emergency_allowed == 1) fl |= 4;
	if (c->att == 1) fl |= 8;
	if (c->pwrc == 1) fl |= 0x10;
	if (c->gprs) fl |= 0x20;
	if (c->si2q) fl |= 0x40;
	if (c->dtx == 0 || c->dtx == 1) fl |= 0x80;
	char *p = it.text; size_t left = sizeof it.text; int w;
#define ADD(...) do { w = snprintf(p, left, __VA_ARGS__); if (w < 0 || (size_t)w >= left) { p += left - 1; left = 1; } else { p += w; left -= (size_t)w; } } while (0)
	ADD("a=%d;f=%u;b=%d;", c->arfcn, c->freq_hz / 1000, c->bsic);
	if (ident) ADD("m=%03d;n=%0*d;l=%d;", c->mcc, c->mnc_digits, c->mnc, c->lac);
	if (c->ci >= 0) ADD("c=%d;", c->ci);
	ADD("r=%.0f;q=%.0f;o=%.0f;x=%x;", c->level_dbfs, c->snr_db, c->cfo_hz, fl);
	if (c->rxlev_min_dbm != -1 || c->t3212_min >= 0) ADD("p=%d,%d,%d,%d;", c->rxlev_min_dbm, c->ms_txpwr_max, c->t3212_min, c->radio_link_timeout);
	if (c->n_neigh > 0) {
		ADD("nb=");
		int i;
		for (i = 0; i < c->n_neigh; i++) {
			char tmp[8]; int tl = snprintf(tmp, sizeof tmp, "%s%d", i ? "," : "", c->neigh[i]);
			if ((size_t)tl + 6 >= left) break;
			ADD("%s", tmp);
		}
		if (i < c->n_neigh) ADD("+%d", c->n_neigh - i);
		ADD(";");
	}
#undef ADD
	g->last_emit = t; g->dirty = 0;
	snprintf(g->last_text, sizeof g->last_text, "%s", it.text);
	emit(user, &it);
}

int gsm_get_cell(const gsm *g, gsm_cell *out)
{
	*out = g->cell;
	return g->cell.bsic >= 0;
}

/* ---------------------------------------------------------------- SCH / BCCH */

/* SCH at nominal abs position p; srch = +- samples. Returns 1 with bsic/fn and the measured burst start. */
static int try_sch(gsm *g, long long p, int srch, int *bsic, long *fn, long long *bstart)
{
	int M = srch + 3 * OSR;
	int n = NB * OSR + 2 * M + NT + 8;
	cf r[NB * OSR + 2 * 128 + NT + 8];
	if (M > 128) return 0;
	if (p - M < g->total - RING + 64 || p - M + n > g->total) return 0;
	fetch(g, p - M, n, r);
	float soft[NB], snr, pwr; int bpos;
	int m = demod(g, r, n, M, srch, SCH_TS, 42, 64, 5, 54, soft, &bpos, &snr, &pwr);
	DBG("SCH try p=%lld srch=%d match=%d bpos-M=%d snr=%.1f\n", p, srch, m, bpos - M, 10*log10f(snr+1e-9f));
	if (m < 48) { g->cell.sch_bad++; return 0; }
	float llr[78];
	for (int i = 0; i < 39; i++) { llr[i] = soft[3 + i]; llr[39 + i] = soft[106 + i]; }
	uint8_t u[39];
	conv_decode(llr, 39, u);
	if (!parity_ok(u, 35, 0x575, 10)) { DBG("SCH crc fail\n"); g->cell.sch_bad++; return 0; }
	uint8_t o[4] = {0};
	for (int i = 0; i < 25; i++) o[i >> 3] |= (uint8_t)(u[i] << (i & 7));   /* LSB first per octet */
	*bsic = o[0] >> 2;
	int t1 = (o[0] & 3) << 9 | o[1] << 1 | o[2] >> 7;
	int t2 = (o[2] >> 2) & 31;
	int t3p = (o[2] & 3) << 1 | (o[3] & 1);
	if (t2 > 25 || t3p > 4) return 0;
	int t3 = 10 * t3p + 1;
	*fn = 51L * (((t3 - t2) % 26 + 26) % 26) + t3 + 51L * 26 * t1;
	if (*fn >= HYPER) return 0;
	g->cell.sch_ok++;
	*bstart = p - M + bpos;
	float lvl = 10 * log10f(pwr / (127.5f * 127.5f) + 1e-12f);
	g->lvl_acc += lvl; g->snr_acc += 10 * log10f(snr + 1e-9f); g->lvl_n++;
	if (g->lvl_n >= 8) {
		g->cell.level_dbfs = g->lvl_acc / g->lvl_n; g->cell.snr_db = g->snr_acc / g->lvl_n;
		g->lvl_acc = g->snr_acc = 0; g->lvl_n = 0;
	} else if (g->cell.level_dbfs == 0) { g->cell.level_dbfs = lvl; g->cell.snr_db = 10 * log10f(snr + 1e-9f); }
	return 1;
}

static int bcch_burst(gsm *g, long long p, int k)
{
	int srch = 10, M = srch + 3 * OSR, n = NB * OSR + 2 * M + NT + 8;
	cf r[NB * OSR + 2 * 22 + NT + 8];
	g->blk_ok[k] = 0;
	if (p - M < g->total - RING + 64 || p - M + n > g->total) return 0;
	fetch(g, p - M, n, r);
	float soft[NB], snr, pwr; int bpos;
	int tsc = g->cell.bsic & 7;
	int m = demod(g, r, n, M, srch, TSC[tsc], 61, 26, 5, 16, soft, &bpos, &snr, &pwr);
	for (int j = 0; j < 57; j++) { g->blk[k][j] = soft[3 + j]; g->blk[k][57 + j] = soft[88 + j]; }
	g->blk_ok[k] = m >= 18;
	DBG("BCCH burst k=%d p=%lld match=%d bpos-M=%d snr=%.1f\n", k, p, m, bpos - M, 10*log10f(snr+1e-9f));
	return m;
}

static void bcch_block(gsm *g)
{
	int good = 0;
	for (int k = 0; k < 4; k++) good += g->blk_ok[k];
	if (good < 3) { g->cell.bcch_bad++; return; }
	float c[456];
	for (int k = 0; k < 456; k++) {
		int B = k % 4, j = 2 * ((49 * k) % 57) + ((k % 8) / 4);
		c[k] = g->blk[B][j];
	}
	uint8_t u[228];
	conv_decode(c, 228, u);
	/* Fire code g(D) = (D^23 + 1)(D^17 + D^3 + 1) */
	const uint64_t fire = (1ull << 40) | (1ull << 26) | (1ull << 23) | (1ull << 17) | (1ull << 3) | 1ull;
	if (!parity_ok(u, 224, fire, 40)) { g->cell.bcch_bad++; return; }
	g->cell.bcch_ok++;
	uint8_t o[23];
	for (int i = 0; i < 23; i++) { int v = 0; for (int b = 0; b < 8; b++) v |= u[8 * i + b] << b; o[i] = (uint8_t)v; }
	DBG("SI mt=%02x:", o[2]); for (int i = 0; i < 23; i++) DBG(" %02x", o[i]); DBG("\n");
	parse_si(g, o);
}

/* ---------------------------------------------------------------- FCCH search */

static void fcch_restart(gsm *g)
{
	g->state = ST_SEARCH;
	g->fs_sum = 0; g->fp_sum = 0; g->fs_fill = 0; g->cand = 0;
}

/* Phase step over DL samples. Lag 6 (1.5 bits) because the channel filter makes neighbouring
   noise samples strongly correlated (0.95 at lag 1), which would pull a lag-1 frequency estimate
   towards 0 Hz in noise; at lag 6 the noise correlation is -0.05. FCCH = 6 * pi/8 = 135 degrees,
   unambiguous for +-90 kHz. */
#define DL 6
static inline cf dprod(const gsm *g, long long k) { return ring_at(g, k) * conjf(ring_at(g, k - DL)); }
static inline float dpow(const gsm *g, long long k)
{
	cf a = ring_at(g, k), b = ring_at(g, k - DL);
	return 0.5f * (crealf(a * conjf(a)) + crealf(b * conjf(b)));
}
static inline double dfreq(cf s) { return cargf(s) * GSM_FS / (2 * M_PI * DL); }

/* frequency of the strongest tone in [f0 - span, f0 + span] over samples [p, p+n): unbiased by
   noise (used for the carrier offset once the FCCH position is known) */
static double tone_freq(const gsm *g, long long p, int n, double f0, double span)
{
	double best = f0;
	for (int pass = 0; pass < 2; pass++) {
		double step = pass ? 25 : 400, c = best, lo = c - (pass ? 450 : span), hi = c + (pass ? 450 : span);
		double m[64]; int nm = 0; double fs0 = lo;
		for (double f = lo; f <= hi + 1e-6 && nm < 64; f += step) {
			cf rot = 1, st = cexpf((float)(-2 * M_PI * f / GSM_FS) * I), acc = 0;
			for (int i = 0; i < n; i++) { acc += ring_at(g, p + i) * rot; rot *= st; if ((i & 127) == 127) rot /= cabsf(rot); }
			m[nm++] = crealf(acc * conjf(acc));
		}
		int im = 0;
		for (int i = 1; i < nm; i++) if (m[i] > m[im]) im = i;
		double d = 0;
		if (im > 0 && im < nm - 1) { double den = m[im - 1] - 2 * m[im] + m[im + 1]; if (den < 0) d = 0.5 * (m[im - 1] - m[im + 1]) / den; }
		best = fs0 + (im + d) * step;
	}
	return best;
}

/* called for each new sample k (abs) while searching */
static void fcch_step(gsm *g, long long k)
{
	if (k < DL + 1) return;
	g->fs_sum += dprod(g, k); g->fp_sum += dpow(g, k);
	if (g->fs_fill < FW) { g->fs_fill++; return; }
	g->fs_sum -= dprod(g, k - FW); g->fp_sum -= dpow(g, k - FW);
	if (k >= g->next_fs_recalc) {          /* refresh the running sums (float drift) */
		cf s = 0; double pp = 0;
		for (long long q = k - FW + 1; q <= k; q++) { s += dprod(g, q); pp += dpow(g, q); }
		g->fs_sum = s; g->fp_sum = pp;
		g->next_fs_recalc = k + 32768;
	}
	float mag2 = crealf(g->fs_sum * conjf(g->fs_sum));
	double pp = g->fp_sum;
	float ratio = pp > 0 ? sqrtf(mag2) / (float)pp : 0;
	if (g->cand) {
		int i = (int)(k - g->cand_k0);
		g->cand_r[i] = ratio; g->cand_s[i] = g->fs_sum;
		if (i == CANDN - 1) {
			/* GMSK data has small phase steps too, so the coherence |S|/P is high everywhere; what
			   singles out the FCCH is the mean phase step (frequency). It rises while the window
			   slides into the burst, is flat at +67.7 kHz (+offset) for ~24 samples while the window
			   lies fully inside, then falls: take the middle of that plateau. */
			float fq[CANDN], fmax = -1e9f; int im = 0;
			for (int q = 0; q < CANDN; q++) { fq[q] = (float)dfreq(g->cand_s[q]); if (fq[q] > fmax) { fmax = fq[q]; im = q; } }
			int a = im, b = im;
			while (a > 0 && fq[a - 1] >= fmax - 1500) a--;
			while (b < CANDN - 1 && fq[b + 1] >= fmax - 1500) b++;
			int mid = (a + b) / 2;
			long long ws = g->cand_k0 + mid - FW + 1;          /* window start ~ burst start + 12 */
			g->fcch_b = ws - 12;
			double f = 0; for (int q = a; q <= b; q++) f += fq[q]; f /= (b - a + 1);
			g->cand = 0;
			if (fabs(f - GSM_FS / 16.0) > 12000) { DBG("FCCH reject k0=%lld f %.0f\n", g->cand_k0, f - GSM_FS / 16.0); return; }
			g->cfo = tone_freq(g, g->fcch_b + 40, 512, f, 3000) - GSM_FS / 16.0;
			g->state = ST_WAIT_SCH;
			DBG("FCCH at %lld cfo %.0f\n", g->fcch_b, g->cfo);
		}
		return;
	}
	if (ratio > 0.3f) {
		double f = dfreq(g->fs_sum) - GSM_FS / 16.0;
		if (fabs(f) < 12000) { g->cand = 1; g->cand_k0 = k; g->cand_r[0] = ratio; g->cand_s[0] = g->fs_sum; }
	}
}

/* FCCH in locked state: refine the carrier offset */
static void fcch_track(gsm *g, long long p)
{
	if (p < g->total - RING + 64 || p + 600 > g->total) return;
	double f = tone_freq(g, p + 40, 512, GSM_FS / 16.0 + g->cfo, 1500) - GSM_FS / 16.0;
	if (fabs(f - g->cfo) > 1400) return;
	g->cfo += 0.25 * (f - g->cfo);
}

/* ---------------------------------------------------------------- scheduler */

static void service(gsm *g, gsm_emit emit, void *user)
{
	if (g->state == ST_WAIT_SCH) {
		long long p = g->fcch_b + FRAME;
		if (p + NB * OSR + 2 * 128 + NT + 8 > g->total) return;
		int bsic; long fn; long long bs;
		if (try_sch(g, p, 100, &bsic, &fn, &bs)) {
			if (g->cell.bsic != bsic) {
				float l = g->cell.level_dbfs, q = g->cell.snr_db;
				cell_reset(g);
				g->cell.level_dbfs = l; g->cell.snr_db = q;
			}
			g->cell.bsic = bsic;
			g->cell.syncs++;
			g->state = ST_LOCKED;
			g->sync_pos = bs; g->sync_fn = fn; g->next_fn = fn + 1;
			g->sch_miss = 0; g->fn_mismatch = 0;
			g->cell.fn = fn;
			g->lock_t = (double)g->total / GSM_FS;
			memset(g->blk_ok, 0, sizeof g->blk_ok);
			g->dirty = 1;
		} else fcch_restart(g);
		return;
	}
	if (g->state != ST_LOCKED) return;
	for (;;) {
		long fn = g->next_fn;
		long long p = g->sync_pos + (long long)(fn - g->sync_fn) * FRAME;
		if (p + NB * OSR + 2 * 30 + NT + 16 > g->total) break;
		if (p - 64 < g->total - RING + 64) { DBG("behind\n"); fcch_restart(g); return; }   /* fell behind */
		int t = (int)(fn % 51);
		if (t % 10 == 0 && t != 50) fcch_track(g, p);
		else if (t % 10 == 1 && t != 51) {
			int bsic; long dfn; long long bs;
			if (try_sch(g, p, 12, &bsic, &dfn, &bs)) {
				if (dfn % HYPER == fn % HYPER && bsic == g->cell.bsic) {
					g->sync_pos = bs; g->sync_fn = fn; g->sch_miss = 0; g->fn_mismatch = 0;
					g->cell.fn = dfn;
				} else {
					/* consistent jump seen twice = real re-sync (or a different cell) */
					if (g->fn_mismatch && (dfn - g->mismatch_fn) == (fn - g->mismatch_pos)) {
						if (bsic != g->cell.bsic) { cell_reset(g); g->cell.bsic = bsic; g->lock_t = (double)g->total / GSM_FS; }
						/* re-base the frame counter on the decoded FN */
						g->sync_pos = bs; g->sync_fn = dfn; g->next_fn = dfn + 1;
						g->cell.fn = dfn;
						g->fn_mismatch = 0; g->sch_miss = 0;
						g->cell.syncs++;
						continue;
					}
					g->fn_mismatch = 1; g->mismatch_fn = dfn; g->mismatch_pos = fn;
					g->sch_miss++;
				}
			} else g->sch_miss++;
			if (g->sch_miss >= 5) { DBG("LOST lock at fn %ld\n", fn); fcch_restart(g); return; }
		} else if (t >= 2 && t <= 5) {
			bcch_burst(g, p, t - 2);
			if (t == 5) bcch_block(g);
		}
		/* frames 6-9, 12-19, ... (CCCH: paging / access grant) are skipped without demodulation */
		g->next_fn = fn + 1;
		if (t == 5 || t == 41) emit_cell(g, emit, user, 0);
	}
}

/* ---------------------------------------------------------------- input */

static void push(gsm *g, float re, float im)
{
	cf z = ((re - 127.5f) + (im - 127.5f) * I) * g->mix;
	g->mix *= g->mix_step;
	if ((g->total & 1023) == 0) g->mix /= cabsf(g->mix);
	/* channel filter: the 1.08 MHz capture also holds the +-200/400 kHz neighbours, which would
	   otherwise dominate the FCCH search and the channel estimate */
	g->cf_re[g->cf_pos] = g->cf_re[g->cf_pos + CF_N] = crealf(z);
	g->cf_im[g->cf_pos] = g->cf_im[g->cf_pos + CF_N] = cimagf(z);
	g->cf_pos = (g->cf_pos + 1) % CF_N;
	const float *xr = g->cf_re + g->cf_pos, *xi = g->cf_im + g->cf_pos;   /* oldest .. newest */
	const float *h = g->cf_h;
	float pr[8] = {0}, pi[8] = {0};          /* 8 explicit lanes: vectorises without -ffast-math */
	for (int i = 0; i < CF_N; i += 8)
		for (int j = 0; j < 8; j++) { pr[j] += h[i + j] * xr[i + j]; pi[j] += h[i + j] * xi[i + j]; }
	float ar = ((pr[0] + pr[4]) + (pr[1] + pr[5])) + ((pr[2] + pr[6]) + (pr[3] + pr[7]));
	float ai = ((pi[0] + pi[4]) + (pi[1] + pi[5])) + ((pi[2] + pi[6]) + (pi[3] + pi[7]));
	g->ring[g->total & (RING - 1)] = ar + ai * I;
	if (g->state == ST_SEARCH) fcch_step(g, g->total);
	g->total++;
}

/* ---------------------------------------------------------------- API */

gsm *gsm_new(uint32_t freq_hz, int lo_offset_hz)
{
	gsm *g = calloc(1, sizeof *g);
	if (!g) return NULL;
	g->freq = freq_hz;
	g->arfcn = gsm_hz_to_arfcn(freq_hz);
	double centre = g->arfcn >= 0 ? (double)gsm_arfcn_to_hz(g->arfcn) : (double)freq_hz;
	double d = centre - (double)freq_hz + lo_offset_hz;   /* channel centre in the IQ -> moved to DC */
	g->mix = 1;
	g->mix_step = cexpf((float)(-2 * M_PI * d / GSM_FS) * I);
	g->next_fs_recalc = 32768;
	/* windowed-sinc low-pass, cut-off 90 kHz (Blackman window): keeps the GMSK main lobe, takes
	   the +-200 kHz neighbours down (tested: a neighbour 10-15 dB stronger still decodes) */
	double sum = 0;
	for (int i = 0; i < CF_N; i++) {
		double t = i - (CF_N - 1) / 2.0, fc = CF_FC / GSM_FS;
		double sinc = t == 0 ? 2 * fc : sin(2 * M_PI * fc * t) / (M_PI * t);
		double w = 0.42 - 0.5 * cos(2 * M_PI * i / (CF_N - 1)) + 0.08 * cos(4 * M_PI * i / (CF_N - 1));
		g->cf_h[i] = (float)(sinc * w); sum += sinc * w;
	}
	for (int i = 0; i < CF_N; i++) g->cf_h[i] = (float)(g->cf_h[i] / sum);
	cell_reset(g);
	fcch_restart(g);
	return g;
}

void gsm_free(gsm *g) { free(g); }

void gsm_process(gsm *g, const unsigned char *iq, int len, gsm_emit emit, void *user)
{
	if (g->arfcn < 0) return;   /* not tuned inside GSM-900: nothing to do */
	int i = 0;
	if (g->half && len > 0) {
		push(g, g->half_b, iq[0]);
		g->half = 0; i = 1;
	}
	for (; i + 1 < len; i += 2) {
		push(g, iq[i], iq[i + 1]);
		if ((g->total & 511) == 0 && g->state != ST_SEARCH) {
			int was = g->state;
			service(g, emit, user);
			if (was != ST_SEARCH && g->state == ST_SEARCH) g->next_fs_recalc = 0;
		}
	}
	if (i < len) { g->half = 1; g->half_b = iq[i]; }
	if (g->state != ST_SEARCH) service(g, emit, user);
	if (g->state == ST_LOCKED) {
		gsm_cell *c = &g->cell;
		c->cfo_hz = (float)g->cfo;
	}
}

/* ---------------------------------------------------------------- band scan: FCCH tone bursts */

static void fft512(cf *x)
{
	const int n = 512;
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) { cf t = x[i]; x[i] = x[j]; x[j] = t; }
	}
	for (int len = 2; len <= n; len <<= 1) {
		cf wl = cexpf((float)(-2 * M_PI / len) * I);
		for (int i = 0; i < n; i += len) {
			cf w = 1;
			for (int k = 0; k < len / 2; k++) {
				cf u = x[i + k], v = x[i + k + len / 2] * w;
				x[i + k] = u + v; x[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}

int gsm_scan_block(const unsigned char *iq, int len, uint32_t centre, gsm_carrier *out, int max)
{
	enum { N = 512, HOP = 128, MAXCH = 7 };
	const double bin = (double)GSM_FS / N;
	int ns = len / 2;
	if (ns < N) return 0;
	int nch = 0, ar[MAXCH]; double off[MAXCH];
	for (int arf = 0; arf < 1024; arf++) {
		if (arf > 124 && arf < 975) continue;      /* GSM-900 (0-124) / E-GSM (975-1023) only */
		uint32_t f = gsm_arfcn_to_hz(arf);
		double d = (double)f - (double)centre;
		if (fabs(d) <= 420000 && nch < MAXCH) { ar[nch] = arf; off[nch] = d; nch++; }
	}
	int hits[MAXCH] = {0}, good[MAXCH] = {0}; long long last[MAXCH], bstart[MAXCH]; float best[MAXCH] = {0}, cfo[MAXCH] = {0};
	double pacc[MAXCH] = {0}; int pn = 0;
	for (int c = 0; c < nch; c++) { last[c] = -100000; bstart[c] = -1000000; }
	float win[N];
	for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / N);
	cf x[N]; float p[N];
	for (int s = 0; s + N <= ns; s += HOP) {
		for (int i = 0; i < N; i++) x[i] = (((float)iq[2 * (s + i)] - 127.5f) + ((float)iq[2 * (s + i) + 1] - 127.5f) * I) * win[i];
		fft512(x);
		for (int i = 0; i < N; i++) p[i] = crealf(x[i] * conjf(x[i]));
		pn++;
		for (int c = 0; c < nch; c++) {
			/* channel: centre +-90 kHz; tone expected at centre + 67.7 kHz (+-10 kHz tuner error) */
			int kc = (int)lround(off[c] / bin), kw = (int)(90000 / bin), kt = (int)lround((off[c] + GSM_FS / 16.0) / bin);
			double tot = 0, tmax = 0; int km = kt;
			for (int k = kc - kw; k <= kc + kw; k++) tot += p[(k % N + N) % N];
			pacc[c] += tot;
			for (int k = kt - 5; k <= kt + 5; k++) { double v = p[(k % N + N) % N]; if (v > tmax) { tmax = v; km = k; } }
			double tone = p[((km - 1) % N + N) % N] + tmax + p[((km + 1) % N + N) % N];
			float frac = tot > 0 ? (float)(tone / tot) : 0;
			if (frac > 0.5f) {
				if (frac > best[c]) {
					best[c] = frac;
					double a = p[((km - 1) % N + N) % N], b = tmax, cc = p[((km + 1) % N + N) % N];
					double den = a - 2 * b + cc, d = den != 0 ? 0.5 * (a - cc) / den : 0;
					cfo[c] = (float)((km + d) * bin - off[c] - GSM_FS / 16.0);
				}
				if (s - last[c] > 2000) {            /* new burst */
					/* FCCH bursts repeat after exactly 10 or 11 TDMA frames (50000 / 55000 samples) */
					long long d = s - bstart[c];
					if (labs((long)(d - 50000)) < 400 || labs((long)(d - 55000)) < 400) good[c]++;
					bstart[c] = s;
					hits[c]++;
				}
				last[c] = s;
			}
		}
	}
	/* every real BCCH in one capture shares the tuner's offset (base stations are accurate to
	   0.05 ppm); a tone far from the strongest carrier's offset is a spur or an intermodulation
	   product of a strong neighbour */
	int ref = -1;
	for (int c = 0; c < nch; c++) if (good[c] >= 1 && (ref < 0 || pacc[c] > pacc[ref])) ref = c;
	int n = 0;
	for (int c = 0; c < nch && n < max; c++) {
		/* at least one correctly spaced pair, and not more tone bursts than a BCCH can send */
		if (good[c] < 1 || hits[c] > 2 + ns / 45000) continue;
		if (ref >= 0 && c != ref && fabsf(cfo[c] - cfo[ref]) > 1500) continue;
		gsm_carrier *o = &out[n++];
		o->arfcn = ar[c]; o->freq_hz = gsm_arfcn_to_hz(ar[c]);
		o->fcch_bursts = good[c] + 1; o->tone_frac = best[c]; o->cfo_hz = cfo[c];
		/* channel power: FFT energy -> mean sample power (Hann window power 0.375) */
		double pm = pacc[c] / pn / ((double)N * N * 0.375) ;
		o->level_dbfs = (float)(10 * log10(pm / (127.5 * 127.5) + 1e-12));
	}
	return n;
}
