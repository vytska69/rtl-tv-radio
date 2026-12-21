/*
 * dmr - ETSI DMR (TS 102 361-1) signalling decoder. GPL-3.0-or-later
 * Signalling written from the ETSI specification; speech via mbelib (ISC), interleave table from DSD (ISC).
 *
 * Chain: complex baseband -> 48 kS/s channel filter -> FM discriminator -> short matched
 * low-pass -> 4FSK symbols at 4800 Bd (10 samples/symbol) -> 24-symbol frame-sync correlator
 * (every sample, all ten timing phases) -> the 132-symbol burst around the sync (plus the
 * 12-symbol CACH before it on base station carriers) -> slot type -> BPTC(196,96) -> CRC.
 *
 * Every decoded field comes out of a CRC- (or Reed-Solomon-) checked block; nothing is guessed.
 *
 * Voice: a voice superframe is six bursts A-F on one slot, 60 ms apart; only A carries the sync, B-F
 * carry embedded signalling in its place, so they are cut out at the timing learned from A. Each burst
 * holds three 72-bit AMBE+2 frames, de-interleaved with the DMR schedule and decoded by mbelib
 * (ISC licence, Core/mbe). Encrypted calls (privacy bit or privacy header) are not played.
 */
#include "dmr.h"
#include "mbe/mbelib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <time.h>

typedef float complex cf;

#define DMR_FS 48000
#define SPS 10                    /* samples per symbol at 48 kS/s */
#define RING 4096                 /* sample history (>= 144 symbols * 10 + margin) */
#define CFIR_N 64

typedef struct { int taps, dec, pos, cnt; float h[CFIR_N]; cf buf[CFIR_N]; } dfir;

static void dfir_init(dfir *f, int taps, int dec, double cutoff)
{
	memset(f, 0, sizeof *f);
	f->taps = taps; f->dec = dec;
	double sum = 0;
	for (int i = 0; i < taps; i++) {
		double m = i - (taps - 1) / 2.0;
		double s = m == 0 ? 2 * cutoff : sin(2 * M_PI * cutoff * m) / (M_PI * m);
		double w = 0.42 - 0.5 * cos(2 * M_PI * i / (taps - 1)) + 0.08 * cos(4 * M_PI * i / (taps - 1));
		f->h[i] = (float)(s * w); sum += f->h[i];
	}
	for (int i = 0; i < taps; i++) f->h[i] /= (float)sum;
}

static int dfir_push(dfir *f, cf x, cf *out)
{
	f->buf[f->pos] = x;
	if (++f->pos == f->taps) f->pos = 0;
	if (++f->cnt < f->dec) return 0;
	f->cnt = 0;
	cf acc = 0;
	int p = f->pos;
	for (int i = 0; i < f->taps; i++) { acc += f->h[i] * f->buf[p]; if (++p == f->taps) p = 0; }
	*out = acc;
	return 1;
}

/* ------------------------------- sync words ------------------------------- */

enum { SY_BS_VOICE, SY_BS_DATA, SY_MS_VOICE, SY_MS_DATA, SY_DM1_VOICE, SY_DM1_DATA, SY_DM2_VOICE, SY_DM2_DATA, SY_N };
static const uint64_t SYNC48[SY_N] = {
	0x755FD7DF75F7ull, 0xDFF57D75DF5Dull,   /* base station sourced voice / data */
	0x7F7D5DD57DFDull, 0xD5D7F77FD757ull,   /* mobile station sourced voice / data */
	0x5D577F7757FFull, 0xF7FDD5DDFD55ull,   /* direct mode time slot 1 voice / data */
	0x7DFFD5F55D5Full, 0xD7557F5FF7F5ull,   /* direct mode time slot 2 voice / data */
};
/* pairs: voice pattern and its data counterpart are bitwise complements, i.e. the same symbols
   negated, so one correlator per pair finds both (sign tells voice from data) */
#define NPAIR 4

static int dibit_to_sym(int d) { return d == 1 ? 3 : d == 0 ? 1 : d == 2 ? -1 : -3; }   /* 01 +3, 00 +1, 10 -1, 11 -3 */

/* ------------------------------ coding helpers ----------------------------- */

static int ham1511_par(const uint8_t *d)   /* d[0..10] -> 4 parity bits (p0..p3 in bits 3..0) */
{
	int p0 = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
	int p1 = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
	int p2 = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
	int p3 = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
	return p0 << 3 | p1 << 2 | p2 << 1 | p3;
}

static int ham139_par(const uint8_t *d)    /* d[0..8] -> 4 parity bits */
{
	int p0 = d[0] ^ d[1] ^ d[3] ^ d[5] ^ d[6];
	int p1 = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7];
	int p2 = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
	int p3 = d[0] ^ d[2] ^ d[4] ^ d[5] ^ d[8];
	return p0 << 3 | p1 << 2 | p2 << 1 | p3;
}

/* single-error correction by trying every bit position (code words are short) */
static int ham_fix(uint8_t *w, int n, int k, int (*par)(const uint8_t *))
{
	int pr = 0;
	for (int i = 0; i < n - k; i++) pr = pr << 1 | w[k + i];
	if (par(w) == pr) return 0;
	for (int e = 0; e < n; e++) {
		w[e] ^= 1;
		int q = 0;
		for (int i = 0; i < n - k; i++) q = q << 1 | w[k + i];
		if (par(w) == q) return 1;
		w[e] ^= 1;
	}
	return -1;
}

void dmr_bptc196_encode(const uint8_t *data96, uint8_t *out196)
{
	uint8_t m[195] = { 0 };
	int di = 0;
	for (int r = 0; r < 9; r++)
		for (int c = 0; c < 11; c++) {
			if (r == 0 && c < 3) continue;            /* R(3) R(2) R(1) reserved = 0 */
			m[r * 15 + c] = data96[di++];
		}
	for (int r = 0; r < 9; r++) {
		int p = ham1511_par(&m[r * 15]);
		for (int i = 0; i < 4; i++) m[r * 15 + 11 + i] = (p >> (3 - i)) & 1;
	}
	for (int c = 0; c < 15; c++) {
		uint8_t col[9];
		for (int r = 0; r < 9; r++) col[r] = m[r * 15 + c];
		int p = ham139_par(col);
		for (int i = 0; i < 4; i++) m[(9 + i) * 15 + c] = (p >> (3 - i)) & 1;
	}
	/* 196 = R(4) + the 13 x 15 matrix: the deinterleaved bit 0 is reserved, matrix bit k is bit k + 1 */
	uint8_t seq[196];
	seq[0] = 0;
	memcpy(seq + 1, m, 195);
	for (int j = 0; j < 196; j++) out196[(j * 181) % 196] = seq[j];
}

/* fix: 0 = take the bits as received, 1 = Hamming-correct rows/columns first */
static int bptc_decode(const uint8_t *in196, uint8_t *data96, int fix)
{
	uint8_t seq[196], *m = seq + 1;   /* seq[0] = R(4), then the 13 x 15 matrix (verified on air) */
	for (int j = 0; j < 196; j++) seq[j] = in196[(j * 181) % 196];
	int corr = 0;
	if (fix) {
		for (int pass = 0; pass < 2; pass++) {
			for (int c = 0; c < 15; c++) {
				uint8_t col[13];
				for (int r = 0; r < 13; r++) col[r] = m[r * 15 + c];
				int e = ham_fix(col, 13, 9, ham139_par);
				if (e > 0) { corr += e; for (int r = 0; r < 13; r++) m[r * 15 + c] = col[r]; }
			}
			for (int r = 0; r < 9; r++) {
				int e = ham_fix(&m[r * 15], 15, 11, ham1511_par);
				if (e > 0) corr += e;
			}
		}
	}
	int di = 0;
	for (int r = 0; r < 9; r++)
		for (int c = 0; c < 11; c++) {
			if (r == 0 && c < 3) continue;
			data96[di++] = m[r * 15 + c];
		}
	return corr;
}

int dmr_bptc196_decode(const uint8_t *in196, uint8_t *data96) { return bptc_decode(in196, data96, 1); }

/* GF(256), primitive polynomial x^8 + x^4 + x^3 + x^2 + 1 */
static uint8_t gexp[512], glog[256];
static void gf_init(void)
{
	static int done;
	if (done) return;
	int x = 1;
	for (int i = 0; i < 255; i++) { gexp[i] = (uint8_t)x; glog[x] = (uint8_t)i; x <<= 1; if (x & 0x100) x ^= 0x11D; }
	for (int i = 255; i < 512; i++) gexp[i] = gexp[i - 255];
	done = 1;
}
static uint8_t gmul(uint8_t a, uint8_t b) { return a && b ? gexp[glog[a] + glog[b]] : 0; }

/* RS(12,9): generator (x - a)(x - a^2)(x - a^3); parity = remainder of lc(x)*x^3, highest first */
void dmr_rs129_parity(const uint8_t *lc9, uint8_t *par3)
{
	gf_init();
	/* g(x) = (x + a)(x + a^2)(x + a^3) = x^3 + g[1] x^2 + g[2] x + g[3]  (char 2: minus = plus) */
	uint8_t a1 = gexp[1], a2 = gexp[2], a3 = gexp[3];
	uint8_t g[4];
	g[0] = 1;
	g[1] = a1 ^ a2 ^ a3;
	g[2] = gmul(a1, a2) ^ gmul(a1, a3) ^ gmul(a2, a3);
	g[3] = gmul(gmul(a1, a2), a3);
	uint8_t reg[3] = { 0 };
	for (int i = 0; i < 9; i++) {
		uint8_t fb = lc9[i] ^ reg[0];
		reg[0] = reg[1] ^ gmul(fb, g[1]);
		reg[1] = reg[2] ^ gmul(fb, g[2]);
		reg[2] = gmul(fb, g[3]);
	}
	memcpy(par3, reg, 3);
}

uint16_t dmr_crc_ccitt(const uint8_t *b, int n)
{
	uint16_t crc = 0;
	for (int i = 0; i < n; i++) {
		crc ^= (uint16_t)b[i] << 8;
		for (int k = 0; k < 8; k++) crc = crc & 0x8000 ? (uint16_t)(crc << 1) ^ 0x1021 : (uint16_t)(crc << 1);
	}
	return crc;
}

uint32_t dmr_golay2008_encode(int data8)
{
	/* shortened extended Golay: parity of the (23,12) code (g = 0xC75) plus overall parity */
	uint32_t r = (uint32_t)(data8 & 0xFF) << 11;
	for (int i = 22; i >= 11; i--) if (r & (1u << i)) r ^= 0xC75u << (i - 11);
	uint32_t cw = (uint32_t)(data8 & 0xFF) << 11 | r;
	int par = __builtin_parity(cw);
	return (uint32_t)(data8 & 0xFF) << 12 | (r << 1) | (uint32_t)par;
}

uint8_t dmr_hamming743(int d)
{
	int d3 = d >> 3 & 1, d2 = d >> 2 & 1, d1 = d >> 1 & 1, d0 = d & 1;
	int h2 = d3 ^ d2 ^ d1, h1 = d2 ^ d1 ^ d0, h0 = d3 ^ d2 ^ d0;
	return (uint8_t)((d & 15) << 3 | h2 << 2 | h1 << 1 | h0);
}

static void bits_to_bytes(const uint8_t *bits, int nbytes, uint8_t *out)
{
	for (int i = 0; i < nbytes; i++) {
		int v = 0;
		for (int k = 0; k < 8; k++) v = v << 1 | bits[i * 8 + k];
		out[i] = (uint8_t)v;
	}
}

/* ------------------------------- decoder state ------------------------------ */

typedef struct {
	uint32_t src, dst;
	int flco, so, valid;
	double last;               /* time of last header/terminator/voice */
	int priv;                  /* privacy header seen for the current call */
	double voice_t;            /* last voice burst */
	/* voice superframe: bursts B-F are cut out 288 symbols apart after the synced burst A */
	long vnext; int vleft; double vgain, vdc;
	long vlast;                /* sample index of the last voice burst A (voice timing runs on samples) */
	int vpair;                 /* sync pattern pair of the voice bursts (data sync = its negation) */
	int vchain;                /* superframes in a row whose burst A sync came exactly where expected */
	int verr;                  /* bit errors corrected in the last voice burst (3 AMBE frames) */
	int vgood;                 /* AMBE frames decoded with few errors in this call (proof of real voice) */
	mbe_parms cur, prev, prev_e;
	char lastfr[4][24]; int has_last, badrun;   /* concealment: the last frame that decoded reliably */
	double novoice_t;   /* last "voice bursts without speech" note */
	/* data packet being collected: header, then 'pk_left' blocks */
	int pk_left, pk_conf, pk_dpf, pk_sap, pk_grp, pk_pad, pk_len, pk_bad, pk_rate;
	uint32_t pk_dst, pk_src;
	uint8_t pk_buf[128 * 24];
} slotstate;

struct dmr {
	uint32_t freq;
	double fs;
	dfir dec, ch;              /* 240k -> 48k, channel */
	int dec_n;
	cf prev;
	float lp[8]; int lp_pos; float lp_sum;
	float mf[2 * 81]; int mf_pos;   /* matched (root raised cosine) filter history, doubled */
	float ring[RING];
	long n;                    /* samples at 48 kS/s */
	float ref[NPAIR][24];
	/* sync tracking */
	long cand_at, cand_first; float cand_score; int cand_pair, cand_sign;
	float cand_hist[32];
	long pending_at; int pending_pair, pending_sign;
	long holdoff;
	int pol;                   /* +1 normal, -1 spectrum inverted (learned from CRC-valid data) */
	int pol_votes;
	/* results */
	int cc;
	unsigned cc_votes[16];
	unsigned syncs, blocks_ok, voice;
	slotstate slot[2];
	double last_status, last_csbk[64];
	int bs;                    /* base station carrier (CACH present) */
	char last_line[192];
	double last_line_t;
	dmr_pcm_cb pcm; void *pcm_user;
	int play_ts; long play_n;     /* the slot being played (one at a time), sample index of its last burst */
	unsigned ambe_frames, ambe_bad, ambe_clean;
	long cur_end; double cur_gain, cur_dc; int cur_pair;   /* burst being handled (for the voice header -> schedule) */
	float cur_u[144];          /* its symbols as levels (+-1, +-3), CACH first: soft input of the rate 3/4 decoder */
	uint32_t pk_last_src; double pk_last_t;   /* the last packet shown: its end-of-data note adds nothing */
	uint32_t pk_seen[8]; double pk_seen_t[8]; int pk_seen_i;   /* packets shown lately (retries are not shown twice) */
	long sc_n; int sc_ts, sc_conf;   /* base station slot clock: time slots alternate every 144 symbols */
};

static double now_s(void);
static void rrc_init(void);
/* DMR AMBE+2 72-bit frame de-interleave schedule: dibit i -> (rW,rX) for its first bit, (rY,rZ) second
   (table from DSD, ISC licence) */
static const uint8_t rW[36] = { 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2 };
static const uint8_t rX[36] = { 23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4 };
static const uint8_t rY[36] = { 0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3 };
static const uint8_t rZ[36] = { 5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0 };

void dmr_set_pcm_cb(dmr *d, dmr_pcm_cb cb, void *user) { d->pcm = cb; d->pcm_user = user; }
void dmr_voice_stats(const dmr *d, unsigned *frames, unsigned *bad, unsigned *clean) { if (frames) *frames = d->ambe_frames; if (bad) *bad = d->ambe_bad; if (clean) *clean = d->ambe_clean; }

/* ---- soft-decision AMBE+2 frame correction (idea: maximum-likelihood Golay with symbol reliabilities, as in
   OnAir's vocoder_fec; this is an own implementation).  C0 is an extended Golay (24,12), C1 a Golay (23,12)
   whitened by a sequence seeded from C0's data.  mbelib alone does hard bounded-distance decoding (3 errors);
   here every one of the 4096 code words is scored by the summed reliability of the bits it disagrees with,
   C0 jointly with C1 (a wrong C0 gives a hopeless C1), and the corrected words are handed to mbelib. */
static unsigned g23[4096];
static void g23_init(void)
{
	if (g23[1]) return;
	for (unsigned d = 0; d < 4096; d++) {
		unsigned r = d << 11;
		for (int i = 22; i >= 11; i--) if (r >> i & 1) r ^= 0xC75u << (i - 11);
		g23[d] = d << 11 | r;
	}
}
/* the k best code words of rx (nb = 23, or 24 with the overall parity in bit 23), by reliability cost */
static void golay_ml(unsigned rx, const float *rel, int nb, int k, unsigned *cw, float *cost)
{
	for (int i = 0; i < k; i++) { cost[i] = 1e30f; cw[i] = 0; }
	for (unsigned d = 0; d < 4096; d++) {
		unsigned c = g23[d];
		if (nb == 24) c |= (unsigned)(__builtin_popcount(c) & 1) << 23;
		unsigned x = c ^ rx;
		float t = 0;
		while (x) { t += rel[__builtin_ctz(x)]; x &= x - 1; }
		if (t >= cost[k - 1]) continue;
		int j = k - 1;
		while (j > 0 && cost[j - 1] > t) { cost[j] = cost[j - 1]; cw[j] = cw[j - 1]; j--; }
		cost[j] = t; cw[j] = c;
	}
}
/* C1 whitening bit for fr[1][j], from C0's 12 data bits (same sequence as mbe_demodulateAmbe3600x2450Data) */
static unsigned c1_white(unsigned d12)
{
	unsigned pr = 16 * d12, w = 0;
	for (int k = 1; k < 24; k++) {
		pr = (173 * pr + 13849) & 0xFFFF;
		int j = 23 - k;   /* k = 1 whitens fr[1][22] */
		w |= (pr >> 15 & 1) << j;
	}
	return w;
}
/* corrects fr in place; returns 1 when the frame is reliable. *e0, *e1: hard bits flipped in C0 / C1 */
static int ambe_soft_fix(char fr[4][24], const float rel[4][24], int *e0, int *e1)
{
	g23_init();
	unsigned rx0 = 0; float r0[24];
	for (int i = 0; i < 23; i++) { rx0 |= (unsigned)fr[0][i + 1] << i; r0[i] = rel[0][i + 1]; }
	rx0 |= (unsigned)fr[0][0] << 23; r0[23] = rel[0][0];
	unsigned rx1 = 0; float r1[23];
	for (int j = 0; j < 23; j++) { rx1 |= (unsigned)fr[1][j] << j; r1[j] = rel[1][j]; }
	unsigned c0[4]; float k0[4];
	golay_ml(rx0, r0, 24, 4, c0, k0);
	float best = 1e30f, bestm = 1e30f; unsigned b0 = 0, b1 = 0, bw = 0;
	for (int i = 0; i < 4; i++) {
		if (k0[i] >= 1e29f) continue;
		unsigned w = c1_white((c0[i] & 0x7FFFFF) >> 11);
		unsigned c1; float k1;
		golay_ml(rx1 ^ w, r1, 23, 1, &c1, &k1);
		float t = k0[i] + k1;
		if (t < best) { bestm = best; best = t; b0 = c0[i]; b1 = c1; bw = w; }
		else if (t < bestm) bestm = t;
	}
	*e0 = __builtin_popcount((b0 ^ rx0) & 0x7FFFFF);
	*e1 = __builtin_popcount(b1 ^ (rx1 ^ bw));
	for (int i = 0; i < 23; i++) fr[0][i + 1] = (char)(b0 >> i & 1);
	fr[0][0] = (char)(b0 >> 23 & 1);
	for (int j = 0; j < 23; j++) fr[1][j] = (char)((b1 ^ bw) >> j & 1);   /* re-whitened: mbelib removes it again */
	/* unreliable: many flips, or a runner-up almost as likely (rel is in symbol units: 1.0 = a full decision step) */
	return !(*e0 >= 5 || *e1 >= 5 || *e0 + *e1 >= 8 || bestm - best < 0.6f);
}

/* the 108+108 payload symbols of one burst (burst symbols 0..53 and 78..131, as levels in units of the
   nominal +-1/+-3 spacing) -> three AMBE frames -> PCM */
#ifdef DMR_AMBE_HOOK
void (*dmr_ambe_hook)(const char *ambe_d, int ok);
#endif
static void voice_burst(dmr *d, int ts, const float *u)
{
	slotstate *s = &d->slot[ts];
	int enc = (s->valid && (s->so & 0x40)) || s->priv;
	/* proof that this is a real call: its voice header was decoded (CRC), or burst A syncs kept arriving
	   exactly one superframe apart */
	int real = (s->valid && (s->flco == 0 || s->flco == 3)) || (s->vchain >= 1 && s->vgood >= 6);
	s->verr = 0;
	if (d->play_ts >= 0 && d->play_ts != ts && d->n - d->play_n < DMR_FS) return;   /* the other slot is talking: one call at a time */
	float pay[108];
	for (int i = 0; i < 54; i++) { pay[i] = u[i]; pay[54 + i] = u[78 + i]; }
	for (int f = 0; f < 3; f++) {
		char fr[4][24], ambe_d[49], es[64];
		float rel[4][24];
		memset(fr, 0, sizeof fr);
		for (int i = 0; i < 4 * 24; i++) rel[i / 24][i % 24] = 1;
		for (int i = 0; i < 36; i++) {
			float x = pay[f * 36 + i], ax = fabsf(x);
			fr[rW[i]][rX[i]] = (char)(x < 0);              /* first bit: the sign (dibits 10, 11 are negative) */
			fr[rY[i]][rZ[i]] = (char)(ax > 2);             /* second bit: outer level (01 = +3, 11 = -3) */
			rel[rW[i]][rX[i]] = ax;
			rel[rY[i]][rZ[i]] = fabsf(ax - 2);
		}
		int e1 = 0, e2 = 0, f0 = 0, f1 = 0;
		short pcm[160];
#ifndef DMR_HARD_AMBE
		int ok = ambe_soft_fix(fr, (const float (*)[24])rel, &f0, &f1);
#else
		int ok = 1;
#endif
		if (ok) { memcpy(s->lastfr, fr, sizeof fr); s->has_last = 1; s->badrun = 0; }
		else s->badrun++;
		float g = 1;
		if (!ok) {   /* conceal: the first bad frame repeats the last good one, softer; later ones are silence */
			if (s->badrun == 1 && s->has_last) { memcpy(fr, s->lastfr, sizeof fr); g = 0.7f; }
			else g = 0;
		}
		mbe_processAmbe3600x2450Frame(pcm, &e1, &e2, es, fr, ambe_d, &s->cur, &s->prev, &s->prev_e, 3);
#ifdef DMR_AMBE_HOOK
		if (dmr_ambe_hook) dmr_ambe_hook(ambe_d, ok);
#endif
		e1 += f0; e2 += f1;
		if (g != 1) for (int i = 0; i < 160; i++) pcm[i] = (short)(pcm[i] * g);
		d->ambe_frames++;
		s->verr += ok ? e1 + e2 : 7;
		if (!ok || e1 + e2 > 6) d->ambe_bad++;
		if (ok && e1 + e2 <= 1) s->vgood++;   /* real AMBE at a decent signal decodes with (almost) no corrections */
		if (ok && e1 + e2 == 0) d->ambe_clean++;
		/* play only clear calls, and only once a few frames decoded cleanly (not a random carrier) */
		if (!enc && real && d->pcm) d->pcm(d->pcm_user, pcm, 160);
	}
	d->play_ts = ts; d->play_n = d->n;
}

/* cut out a scheduled sync-less voice burst (B-F) whose sync-position symbol 77 is at sample end */
static float at(const dmr *d, long idx);
static void voice_scheduled(dmr *d, int ts, long end)
{
	slotstate *s = &d->slot[ts];
	float u[132];
	float c = 0, a = 0;
	for (int j = 0; j < 132; j++) {
		float x = at(d, end - (long)(77 - j) * SPS);
		u[j] = (float)((x - s->vdc) / s->vgain);
		if (j >= 54 && j < 78) { c += d->ref[s->vpair][j - 54] * (x - (float)s->vdc); a += fabsf(x - (float)s->vdc); }
	}
	/* a data sync in the middle (terminator, control block): the voice has ended */
	if (a > 0 && c / a < -2.0f) { s->vleft = 0; return; }
	voice_burst(d, ts, u);
}

dmr *dmr_new(uint32_t freq, double fs)
{
	dmr *d = calloc(1, sizeof *d);
	if (!d) return NULL;
	d->freq = freq;
	d->fs = fs;
	d->dec_n = (int)lround(fs / DMR_FS);
	rrc_init();
	if (d->dec_n < 1) d->dec_n = 1;
	dfir_init(&d->dec, 60, d->dec_n, 12000.0 / fs);
	dfir_init(&d->ch, 48, 1, 6250.0 / DMR_FS);
	for (int p = 0; p < NPAIR; p++) {
		uint64_t s = SYNC48[p * 2];
		for (int i = 0; i < 24; i++) d->ref[p][i] = (float)dibit_to_sym((int)(s >> (46 - 2 * i)) & 3);
	}
	d->cc = -1;
	d->pol = 1;
	d->play_ts = -1;
	for (int i = 0; i < 2; i++) mbe_initMbeParms(&d->slot[i].cur, &d->slot[i].prev, &d->slot[i].prev_e);
	d->pending_at = -1;
	d->cand_at = -1;
	return d;
}

void dmr_free(dmr *d) { free(d); }

void dmr_stats(const dmr *d, unsigned *syncs, unsigned *blocks_ok, unsigned *voice)
{
	if (syncs) *syncs = d->syncs;
	if (blocks_ok) *blocks_ok = d->blocks_ok;
	if (voice) *voice = d->voice;
}
int dmr_colour_code(const dmr *d) { return d->cc; }

static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

static void emit_line(dmr *d, const char *title, const char *text, uint32_t id, dmr_emit emit, void *user)
{
	double t = now_s();
	if (!strcmp(text, d->last_line) && t - d->last_line_t < 10) return;   /* no repeats within 10 s */
	snprintf(d->last_line, sizeof d->last_line, "%s", text);
	d->last_line_t = t;
	sdr_item it;
	memset(&it, 0, sizeof it);
	it.t = t;
	it.kind = SDR_IT_LOG;
	it.id = id;
	snprintf(it.title, sizeof it.title, "%s", title);
	snprintf(it.text, sizeof it.text, "%s", text);
	emit(user, &it);
}

static const char *so_text(int so, char *buf, size_t n)
{
	snprintf(buf, n, "%s%s%s", so & 0x80 ? "EMERGENCY, " : "", so & 0x40 ? "encrypted (privacy on)" : "not encrypted",
	         so & 0x08 ? ", broadcast" : "");
	return buf;
}

/* full link control (72 bits as 9 bytes) from a voice header / terminator */
static void handle_lc(dmr *d, int ts, const uint8_t *lc, int term, dmr_emit emit, void *user)
{
	int flco = lc[0] & 0x3F, fid = lc[1], so = lc[2];
	uint32_t dst = (uint32_t)lc[3] << 16 | lc[4] << 8 | lc[5];
	uint32_t src = (uint32_t)lc[6] << 16 | lc[7] << 8 | lc[8];
	slotstate *s = &d->slot[ts];
	int same = s->valid && s->src == src && s->dst == dst && s->flco == flco;
	s->src = src; s->dst = dst; s->flco = flco; s->so = so; s->valid = 1;
	s->last = now_s();
	if (term) { s->vlast = 0; s->vleft = 0; }
	else if (!same || s->vleft == 0) {
		/* voice header: burst A follows one TDMA frame (288 symbols) later on this slot, schedule A-F now
		   (works even if the sync detector misses that A) */
		mbe_initMbeParms(&s->cur, &s->prev, &s->prev_e); s->has_last = 0; s->badrun = 0;
		s->vgood = 0; s->vchain = 0;
		s->vgain = d->cur_gain; s->vdc = d->cur_dc; s->vpair = d->cur_pair;
		s->vnext = d->cur_end + 288L * SPS;
		s->vlast = s->vnext;
		s->vleft = 6;
	}
	if (term) { s->valid = 0; }
	if (same && !term) return;
	char title[32], text[192], sob[64];
	snprintf(title, sizeof title, "DMR TS%d", ts + 1);
	const char *what = flco == 0 ? "group call" : flco == 3 ? "individual call" : NULL;
	int enc = (so & 0x40) || s->priv;
	if (what)
		snprintf(text, sizeof text, "%s%s %s %u from radio %u, %s%s. Colour code %d.", term ? "end of " : "",
		         what, flco == 0 ? "to talkgroup" : "to radio", dst, src,
		         enc ? (so & 0x80 ? "EMERGENCY, encrypted" : "encrypted") : so_text(so, sob, sizeof sob),
		         fid ? "" : "", d->cc);
	else if (flco == 48 && fid == 0) {   /* terminator of a data transfer (TD_LC): its addresses sit one octet earlier */
		uint32_t src = (uint32_t)lc[5] << 16 | lc[6] << 8 | lc[7];
		if (src == d->pk_last_src && now_s() - d->pk_last_t < 30) { if (term) s->priv = 0; return; }   /* the packet itself was shown */
		snprintf(text, sizeof text, "End of data from radio %u %s %u. Colour code %d.",
		         (uint32_t)lc[5] << 16 | lc[6] << 8 | lc[7], lc[1] & 0x80 ? "to talkgroup" : "to radio",
		         (uint32_t)lc[2] << 16 | lc[3] << 8 | lc[4], d->cc);
	} else
		/* not a group or individual voice call: a manufacturer or data link control; its service options byte
		   does not mean "encrypted / not encrypted", so it is not reported */
		snprintf(text, sizeof text, "Short transmission, no speech: link control type %d (feature set %d), to %u from %u. Colour code %d.",
		         flco, fid, dst, src, d->cc);
	if (!enc && what && !term) {
		size_t l = strlen(text);
		snprintf(text + l, sizeof text - l, " Playing the speech.");
	}
	if (term) s->priv = 0;
	emit_line(d, title, text, dst, emit, user);
}

__attribute__((unused)) static const char *dt_name(int dt)
{
	static const char *n[16] = { "privacy header", "voice header", "terminator", "control block", "multi-block header",
	                             "multi-block continuation", "data header", "rate 1/2 data", "rate 3/4 data", "idle",
	                             "rate 1 data", "unified data", "?", "?", "?", "?" };
	return n[dt & 15];
}

/* decode the info part of a data burst (196 bits) of type dt; returns 1 if a CRC/RS check passed */
/* ------------------------------- data packets -------------------------------
   ETSI TS 102 361-1 clause 9.2.6 (data header), annex B.2.4 (rate 3/4 trellis), B.3.9 (message CRC-32),
   TS 102 361-3 (packet data).  Own implementation; the tables are the standard's. */
static const uint8_t trel_pt[8][8] = {   /* table B.7: state, input tribit -> constellation point */
	{ 0, 8, 4, 12, 2, 10, 6, 14 }, { 4, 12, 2, 10, 6, 14, 0, 8 }, { 1, 9, 5, 13, 3, 11, 7, 15 }, { 5, 13, 3, 11, 7, 15, 1, 9 },
	{ 3, 11, 7, 15, 1, 9, 5, 13 }, { 7, 15, 1, 9, 5, 13, 3, 11 }, { 2, 10, 6, 14, 0, 8, 4, 12 }, { 6, 14, 0, 8, 4, 12, 2, 10 } };
static const int8_t trel_sym[16][2] = {  /* table B.8: point -> the two 4FSK symbols */
	{ 1, -1 }, { -1, -1 }, { 3, -3 }, { -3, -3 }, { -3, -1 }, { 3, -1 }, { -1, -3 }, { 1, -3 },
	{ -3, 3 }, { 3, 3 }, { -1, 1 }, { 1, 1 }, { 1, 3 }, { -1, 3 }, { 3, 1 }, { -3, 1 } };
static int trel_ilv(int k)                /* table B.9: transmit dibit k carries encoder dibit trel_ilv(k) */
{
	int base, j;
	if (k < 26) { base = 0; j = k; } else if (k < 50) { base = 2; j = k - 26; } else if (k < 74) { base = 4; j = k - 50; } else { base = 6; j = k - 74; }
	return base + 8 * (j / 2) + (j & 1);
}
/* Viterbi over the 8-state code with the squared distance of the received levels (soft) as the metric;
   returns the mean squared distance per symbol of the winning path (small = clean), or -1 */
static float trellis34(const float *rx98, uint8_t out[18])
{
	float e[98], m[8], nm[8];
	uint8_t from[49][8];
	for (int k = 0; k < 98; k++) e[trel_ilv(k)] = rx98[k];
	for (int s = 0; s < 8; s++) m[s] = s ? 1e30f : 0;
	for (int i = 0; i < 49; i++) {
		for (int t = 0; t < 8; t++) nm[t] = 1e30f;
		for (int s = 0; s < 8; s++) {
			if (m[s] > 1e29f) continue;
			for (int t = 0; t < 8; t++) {
				if (i == 48 && t) continue;          /* the last tribit flushes the encoder with 000 */
				const int8_t *c = trel_sym[trel_pt[s][t]];
				float a = e[2 * i] - c[0], b = e[2 * i + 1] - c[1], x = m[s] + a * a + b * b;
				if (x < nm[t]) { nm[t] = x; from[i][t] = (uint8_t)s; }
			}
		}
		memcpy(m, nm, sizeof m);
	}
	if (m[0] > 1e29f) return -1;
	int tri[49], st = 0;
	for (int i = 48; i >= 0; i--) { tri[i] = st; st = from[i][st]; }
	memset(out, 0, 18);
	for (int i = 0; i < 48; i++)
		for (int b = 0; b < 3; b++) if (tri[i] >> (2 - b) & 1) out[(i * 3 + b) / 8] |= (uint8_t)(0x80 >> ((i * 3 + b) % 8));
	return m[0] / 98;
}
/* message CRC-32 (B.3.9): polynomial 04C11DB7, start 0, the two octets of each 16-bit word low one first */
static uint32_t crc32_msg(const uint8_t *p, int n)
{
	uint32_t c = 0;
	for (int i = 0; i < n; i++) {
		uint8_t b = (i & 1) ? p[i - 1] : (i + 1 < n ? p[i + 1] : p[i]);
		c ^= (uint32_t)b << 24;
		for (int k = 0; k < 8; k++) c = c & 0x80000000u ? (c << 1) ^ 0x04C11DB7u : c << 1;
	}
	return c;
}
static const char *sap_name(int sap)
{
	switch (sap) {
	case 0: return "unified data transport"; case 2: return "TCP/IP with a compressed header";
	case 3: return "UDP/IP with a compressed header"; case 4: return "IP"; case 5: return "address resolution (ARP)";
	case 9: return "manufacturer's own format"; case 10: return "short data"; default: return "data";
	}
}
/* what the packet is, from its IP/UDP header and well-known ports; contents (positions, message texts)
   are not shown: they are other people's private data */
static void packet_kind(const uint8_t *p, int n, int sap, char *out, size_t on)
{
	if (sap == 4 && n >= 20 && p[0] >> 4 == 4) {
		int ihl = (p[0] & 15) * 4, proto = p[9];
		char ip[64];
		snprintf(ip, sizeof ip, "%d.%d.%d.%d to %d.%d.%d.%d", p[12], p[13], p[14], p[15], p[16], p[17], p[18], p[19]);
		if (proto == 17 && n >= ihl + 8) {
			int sp = p[ihl] << 8 | p[ihl + 1], dp = p[ihl + 2] << 8 | p[ihl + 3], len = n - ihl - 8;
			int port = (sp == 4001 || sp == 4005 || sp == 4007 || sp == 4008 || sp == 3002 || sp == 3003) ? sp : dp;
			const char *what = port == 4001 ? "a location report (Motorola LRRP); the position is not shown"
			                 : port == 4005 ? "a radio registration (Motorola ARS)"
			                 : port == 4007 ? "a text message (Motorola TMS); the text is not shown"
			                 : port == 4008 ? "telemetry (Motorola)"
			                 : port == 3002 ? "a radio registration (Hytera)"
			                 : port == 3003 ? "a location report (Hytera); the position is not shown" : NULL;
			const uint8_t *u = p + ihl + 8;
			if (port == 4005 && len >= 3) {   /* ARS: 2 length octets, then the header; device registration carries the radio's ID text */
				int type = u[2] & 15, k = 3;
				while (k < len && (u[k - 1] & 0x80) && k < 6) k++;   /* extension header octets */
				char id[32] = "";
				if (type == 0 && k < len) {
					int l = u[k];
					if (l > 0 && k + 1 + l <= len && l < (int)sizeof id) {
						for (int i = 0; i < l; i++) id[i] = (char)(isprint(u[k + 1 + i]) ? u[k + 1 + i] : '?');
						id[l] = 0;
					}
				}
				if (type == 0) snprintf(out, on, "Motorola ARS registration of radio %s (switched on or came into range), IP %s",
				                        id[0] ? id : "?", ip);
				else snprintf(out, on, "Motorola ARS message type %d, IP %s, %d bytes", type, ip, len);
				return;
			}
			if (what) snprintf(out, on, "%s, IP %s, %d bytes", what, ip, len);
			else snprintf(out, on, "UDP data, IP %s, ports %d to %d, %d bytes", ip, sp, dp, len);
		} else snprintf(out, on, "IP protocol %d, IP %s, %d bytes", proto, ip, n);
		return;
	}
	snprintf(out, on, "%s, %d bytes", sap_name(sap), n);
}
static void packet_done(dmr *d, int ts, dmr_emit emit, void *user)
{
	slotstate *s = &d->slot[ts];
	char title[32], text[192], kind[128];
	snprintf(title, sizeof title, "DMR TS%d", ts + 1);
	int n = s->pk_len;
	if (n < 4) return;
	uint32_t rx = (uint32_t)s->pk_buf[n - 1] << 24 | s->pk_buf[n - 2] << 16 | s->pk_buf[n - 3] << 8 | s->pk_buf[n - 4];
	uint32_t c = crc32_msg(s->pk_buf, n - 4);
	int ok = !s->pk_bad && c == rx;
#ifdef DMR_DEBUG_DATA
	fprintf(stderr, "PKT ts %d dpf %d sap %d pad %d conf %d rate %d bad %d len %d crc calc %08x rx-le %08x rx-be %08x :", ts, s->pk_dpf, s->pk_sap, s->pk_pad, s->pk_conf, s->pk_rate, s->pk_bad, n, c, rx,
	        (uint32_t)s->pk_buf[n - 4] << 24 | s->pk_buf[n - 3] << 16 | s->pk_buf[n - 2] << 8 | s->pk_buf[n - 1]);
	for (int i = 0; i < n; i++) fprintf(stderr, " %02x", s->pk_buf[i]);
	fprintf(stderr, "\n");
#endif
	if (ok) {   /* a confirmed packet is sent again until acknowledged, often on both slots: show it once */
		double t = now_s();
		for (int i = 0; i < 8; i++) if (d->pk_seen[i] == c && t - d->pk_seen_t[i] < 30) { s->pk_left = 0; return; }
		d->pk_seen[d->pk_seen_i] = c; d->pk_seen_t[d->pk_seen_i] = t; d->pk_seen_i = (d->pk_seen_i + 1) & 7;
	}
	d->pk_last_src = s->pk_src; d->pk_last_t = now_s();
	int pl = n - 4 - s->pk_pad;
	if (pl < 0) pl = 0;
	if (ok) packet_kind(s->pk_buf, pl, s->pk_sap, kind, sizeof kind);
	else snprintf(kind, sizeof kind, "%s, %d bytes, damaged in reception (checksum wrong)", sap_name(s->pk_sap), pl);
	snprintf(text, sizeof text, "Data from radio %u %s %u: %s. Colour code %d.", s->pk_src, s->pk_grp ? "to talkgroup" : "to radio", s->pk_dst, kind, d->cc);
	emit_line(d, title, text, s->pk_dst, emit, user);
	s->pk_left = 0;
}
/* one data block (rate 1/2: 12 octets from the BPTC, rate 3/4: 18 from the trellis) of the packet being collected */
static void packet_block(dmr *d, int ts, const uint8_t *by, int nb, int bad, dmr_emit emit, void *user)
{
	slotstate *s = &d->slot[ts];
	if (s->pk_left <= 0) return;
	int skip = s->pk_conf ? 2 : 0;   /* confirmed: serial number and CRC-9 first */
	if (s->pk_len + nb - skip <= (int)sizeof s->pk_buf) { memcpy(s->pk_buf + s->pk_len, by + skip, (size_t)(nb - skip)); s->pk_len += nb - skip; }
	s->pk_bad |= bad;
	if (--s->pk_left == 0) packet_done(d, ts, emit, user);
}

static int handle_data(dmr *d, int ts, int dt, const uint8_t *info, dmr_emit emit, void *user)
{
	uint8_t bits[96], by[12];
	for (int fix = 0; fix < 2; fix++) {
		bptc_decode(info, bits, fix);
		bits_to_bytes(bits, 12, by);
		if (dt == 1 || dt == 2) {                    /* voice LC header / terminator: RS(12,9), mask */
			static const uint8_t mask[2][3] = { { 0x96, 0x96, 0x96 }, { 0x99, 0x99, 0x99 } };
			uint8_t p[3], rx[3];
			for (int i = 0; i < 3; i++) rx[i] = by[9 + i] ^ mask[dt - 1][i];
			dmr_rs129_parity(by, p);
			int ok = !memcmp(p, rx, 3) || (p[0] == rx[2] && p[1] == rx[1] && p[2] == rx[0]);
			if (!ok) continue;
			handle_lc(d, ts, by, dt == 2, emit, user);
			return 1;
		}
		if (dt == 0 || dt == 3 || dt == 6) {         /* PI header / CSBK / data header: CRC-CCITT, mask */
			static const uint16_t mask[7] = { 0x6969, 0, 0, 0xA5A5, 0, 0, 0xCCCC };
			uint16_t rx = (uint16_t)(by[10] << 8 | by[11]) ^ mask[dt];
			uint16_t c = dmr_crc_ccitt(by, 10);
			if (c != rx && (uint16_t)~c != rx) continue;
			char title[32], text[192];
			snprintf(title, sizeof title, "DMR TS%d", ts + 1);
			if (dt == 0) {
				d->slot[ts].priv = 1;
				int alg = by[0] >> 5 & 7, key = by[4];
				snprintf(text, sizeof text, "Encryption (privacy) header: algorithm %d, key %d, to %u. The call is encrypted. Colour code %d.",
				         alg, key, (uint32_t)by[7] << 16 | by[8] << 8 | by[9], d->cc);
				emit_line(d, title, text, 0, emit, user);
			} else if (dt == 3) {
				int op = by[0] & 0x3F, fid = by[1];
				double t = now_s();
				if (t - d->last_csbk[op] > 30) {
					d->last_csbk[op] = t;
					uint32_t a = (uint32_t)by[4] << 16 | by[5] << 8 | by[6], b = (uint32_t)by[7] << 16 | by[8] << 8 | by[9];
					const char *nm = fid == 16 ? (op == 58 ? "Capacity Plus trunking: control" : op == 59 ? "Capacity Plus trunking: neighbour sites"
					                              : op == 62 ? "Capacity Plus trunking: channel status" : "Motorola trunking control block")
					               : fid == 0 && op == 4 ? "unit-to-unit voice request" : fid == 0 && op == 5 ? "unit-to-unit answer"
					               : fid == 0 && op == 38 ? "negative acknowledge" : fid == 0 && op == 56 ? "base station activation"
					               : fid == 0 && op == 61 ? "preamble before a data packet" : "control block";
					if (fid == 16)   /* a Motorola trunking system: one line, not the raw fields */
						snprintf(text, sizeof text, "%s (opcode %d). Colour code %d.", nm, op, d->cc);
					else
						snprintf(text, sizeof text, "%s (opcode %d, feature set %d), addresses %u and %u. Colour code %d.", nm, op, fid, a, b, d->cc);
					emit_line(d, title, text, 0, emit, user);
				}
			} else {
				int dpf = by[0] & 15, grp = by[0] >> 7 & 1, sap = by[1] >> 4;
				uint32_t dst = (uint32_t)by[2] << 16 | by[3] << 8 | by[4], src = (uint32_t)by[5] << 16 | by[6] << 8 | by[7];
				slotstate *s = &d->slot[ts];
				if (s->pk_left > 0) packet_done(d, ts, emit, user);   /* the previous one lost blocks */
				if (dpf == 2 || dpf == 3) {           /* unconfirmed / confirmed packet: blocks follow */
					s->pk_dpf = dpf; s->pk_conf = dpf == 3; s->pk_sap = sap; s->pk_grp = grp;
					s->pk_dst = dst; s->pk_src = src;
					s->pk_pad = (by[0] >> 4 & 1) << 4 | (by[1] & 15);
					s->pk_left = by[8] & 0x7F; s->pk_len = 0; s->pk_bad = 0; s->pk_rate = 0;
					if (s->pk_left == 0) {
						snprintf(text, sizeof text, "Empty data packet from radio %u %s %u. Colour code %d.", src, grp ? "to talkgroup" : "to radio", dst, d->cc);
						emit_line(d, title, text, dst, emit, user);
					}
				} else {
					const char *nm = dpf == 1 ? "acknowledgement of a data packet" : dpf == 0 ? "unified data transport"
					               : dpf == 13 ? "short data message" : dpf == 14 ? "short status data" : dpf == 15 ? "manufacturer's own data" : "data";
					snprintf(text, sizeof text, "%s from radio %u %s %u. Colour code %d.", nm, src, grp ? "to talkgroup" : "to radio", dst, d->cc);
					text[0] = (char)toupper((unsigned char)text[0]);
					emit_line(d, title, text, dst, emit, user);
				}
			}
			return 1;
		}
		if (dt == 7 && d->slot[ts].pk_left > 0) {   /* rate 1/2 data block: BPTC, checked by the packet CRC */
			packet_block(d, ts, by, 12, 0, emit, user);
			return 1;
		}
		if (dt == 8 && d->slot[ts].pk_left > 0) {   /* rate 3/4 data block: trellis on the soft symbols */
			float rx[98];
			uint8_t o[18];
			for (int k = 0; k < 49; k++) rx[k] = d->cur_u[12 + k];          /* info dibits 0..48: burst symbols 0..48 */
			for (int k = 49; k < 98; k++) rx[k] = d->cur_u[12 + 83 + k - 49]; /* 49..97: burst symbols 83..131 */
			float q = trellis34(rx, o);
			packet_block(d, ts, o, 18, q < 0, emit, user);
			return 1;
		}
		return 0;                                    /* idle data: no check we use */
	}
	return 0;
}

/* sample index -> filtered value */
static float at(const dmr *d, long idx) { return d->ring[((idx % RING) + RING) % RING]; }

/* time slot of a base station burst: the CACH TC bit (only trusted when its TACT Hamming (7,4) word checks)
   voted against the slot rhythm (TS1, TS2, TS1 ... every 144 symbols), so one bad CACH cannot move a call
   to the other slot */
static int slot_clock(dmr *d, long end, const uint8_t *bits)
{
	static const int pos[7] = { 0, 4, 8, 12, 14, 18, 22 };
	int w = 0;
	for (int i = 0; i < 7; i++) w = w << 1 | bits[pos[i]];
	int obs = dmr_hamming743(w >> 3) == w ? (w >> 5 & 1) : -1;
	long per = 144L * SPS;
	if (!d->sc_n || end - d->sc_n > 2L * DMR_FS) {   /* no recent burst: start from what the CACH says */
		d->sc_ts = obs >= 0 ? obs : bits[4]; d->sc_conf = 0; d->sc_n = end;
		return d->sc_ts;
	}
	double kf = (double)(end - d->sc_n) / per;
	long k = lround(kf);
	/* a locked carrier sends a burst exactly every 144 symbols: a sync off that raster is a chance match
	   inside a payload (embedded signalling, idle data), not a burst */
	if (d->sc_conf >= 4 && fabs(kf - k) * per > 4 * SPS) return -1;
	int pred = d->sc_ts ^ (int)(k & 1);
	if (obs >= 0) {
		if (obs == pred) { if (d->sc_conf < 8) d->sc_conf++; }
		else if (--d->sc_conf < 0) { pred = obs; d->sc_conf = 0; }
	}
	d->sc_ts = pred; d->sc_n = end;
	return pred;
}

static void process_burst(dmr *d, long end, int pair, int sign, dmr_emit emit, void *user)
{
	/* end = sample of the last sync symbol (burst symbol 77). Symbol j of the burst: end - (77-j)*SPS */
	float v[144];
	for (int j = -12; j < 132; j++) v[j + 12] = at(d, end - (long)(77 - j) * SPS);
	/* level and DC from the 24 sync symbols (exact known values) */
	double sxy = 0, sxx = 0, sx = 0, sy = 0;
	for (int i = 0; i < 24; i++) {
		double x = d->ref[pair][i] * sign, y = v[12 + 54 + i];
		sxy += x * y; sxx += x * x; sx += x; sy += y;
	}
	double gain = (24 * sxy - sx * sy) / (24 * sxx - sx * sx);
	double dc = (sy - gain * sx) / 24;
	if (gain <= 0) return;
	int dib[144];
	for (int j = 0; j < 144; j++) {
		double u = (v[j] - dc) / gain;
		dib[j] = u > 2 ? 1 : u > 0 ? 0 : u > -2 ? 2 : 3;
	}
	uint8_t bits[288];
	for (int j = 0; j < 144; j++) { bits[2 * j] = dib[j] >> 1 & 1; bits[2 * j + 1] = dib[j] & 1; }
	const uint8_t *b = bits + 24;          /* the 264 burst bits; bits[0..23] is the CACH */
	/* time slot: direct mode patterns carry it; on base station carriers the CACH TC bit does */
	int ts = 0;
	if (pair == 2) ts = 0;
	else if (pair == 3) ts = 1;
	else if (pair == 0) {
		d->bs = 1; ts = slot_clock(d, end, bits);
		if (ts < 0) { if (sign > 0) return; ts = bits[4]; }   /* off the raster: a voice sync there is a chance match; data still gets its CRC check */
	}
	int voice = sign > 0;                  /* the voice pattern (positive correlation) vs data (negated) */
	if (voice) {
		/* a voice sync alone is not proof of DMR (other signals can correlate): count it, but only report
		   voice once this carrier has produced a CRC-checked block */
		d->voice++;
		if (d->cc < 0) return;
		slotstate *s = &d->slot[ts];
		double t = now_s();
		/* inside a running superframe the next burst A can only come where the schedule expects it: a
		   voice sync anywhere else is a chance match in the embedded-signalling field of B-F */
		int aligned = labs(end - s->vnext) <= 3 * SPS && end - s->vlast < 3 * 6 * 288L * SPS;
		if (s->vleft > 0 && !(aligned && s->vleft == 6)) return;
		if (!aligned && s->vlast && end - s->vlast < 2 * 6 * 288L * SPS) return;
		if (!aligned) {   /* new call (header missed) or after a gap: fresh codec state */
			mbe_initMbeParms(&s->cur, &s->prev, &s->prev_e); s->has_last = 0; s->badrun = 0;
			s->vgood = 0; s->vchain = 0;
		} else s->vchain++;
		/* announce voice only once its frames proved to be speech (header, or clean AMBE frames one superframe
		   apart); voice-sync bursts whose frames never decode are data or another coding, said once in a while */
		int real = (s->valid && (s->flco == 0 || s->flco == 3)) || (s->vchain >= 1 && s->vgood >= 6);
		if (real && t - s->voice_t > 3 && t - s->last > 3) {
			char title[32], text[192];
			int enc = (s->valid && (s->so & 0x40)) || s->priv;
			snprintf(title, sizeof title, "DMR TS%d", ts + 1);
			snprintf(text, sizeof text, "Voice on time slot %d%s. Colour code %d.", ts + 1,
			         enc ? ", encrypted" : ", playing the speech", d->cc);
			emit_line(d, title, text, 0, emit, user);
		}
		if (!real && aligned && s->vchain >= 2 && s->vgood == 0 && t - s->novoice_t > 30) {
			char title[32], text[192];
			snprintf(title, sizeof title, "DMR TS%d", ts + 1);
			snprintf(text, sizeof text, "Time slot %d sends bursts marked as voice, but they hold no decodable speech (data or another coding). Colour code %d.", ts + 1, d->cc);
			emit_line(d, title, text, 0, emit, user);
			s->novoice_t = t;
		}
		if (real) s->voice_t = t;
		s->vlast = end;
		/* bursts A-F of this superframe are cut out by the scheduler, 288 symbols (60 ms) apart */
		s->vgain = gain; s->vdc = dc; s->vpair = pair;
		s->vnext = end;
		s->vleft = 6;
		return;
	}
	/* data burst: slot type = bits 98..107 and 156..165 (colour code 4, data type 4, Golay parity 12) */
	int st[20];
	for (int i = 0; i < 10; i++) { st[i] = b[98 + i]; st[10 + i] = b[156 + i]; }
	int cc = st[0] << 3 | st[1] << 2 | st[2] << 1 | st[3];
	int dt = st[4] << 3 | st[5] << 2 | st[6] << 1 | st[7];
	{	/* the slot type is a Golay (20,8) word: the nearest code word corrects up to 3 bit errors */
		uint32_t rx = 0;
		for (int i = 0; i < 20; i++) rx = rx << 1 | (uint32_t)st[i];
		int bd = 99, bv = 0;
		for (int v8 = 0; v8 < 256; v8++) { int e = __builtin_popcount(dmr_golay2008_encode(v8) ^ rx); if (e < bd) { bd = e; bv = v8; } }
		if (bd <= 3) { cc = bv >> 4; dt = bv & 15; }
	}
	uint8_t info[196];
	memcpy(info, b, 98);
	memcpy(info + 98, b + 166, 98);
	/* colour code: majority over the blocks whose CRC passed (its 4 bits alone are only Golay-protected) */
	int prev_cc = d->cc, show = d->cc >= 0 ? d->cc : cc;
	int save = d->cc;
	d->cc = show;
	d->cur_end = end; d->cur_gain = gain; d->cur_dc = dc; d->cur_pair = pair;
	for (int j = 0; j < 144; j++) d->cur_u[j] = (float)((v[j] - dc) / gain);
	int okd = handle_data(d, ts, dt, info, emit, user);
	static const int tryt[5] = { 1, 2, 3, 0, 6 };
	for (int k = 0; k < 5 && !okd; k++) if (tryt[k] != dt) okd = handle_data(d, ts, tryt[k], info, emit, user);
	d->cc = save;
	if (okd) {
		d->blocks_ok++;
		d->cc_votes[cc]++;
		int bestc = 0;
		for (int i = 1; i < 16; i++) if (d->cc_votes[i] > d->cc_votes[bestc]) bestc = i;
		d->cc = bestc;
		if (prev_cc != d->cc) {
			char text[192];
			snprintf(text, sizeof text, "DMR %s carrier, colour code %d.", d->bs ? "base station (repeater)" : pair == 1 ? "mobile" : "direct mode", d->cc);
			emit_line(d, "DMR", text, 0, emit, user);
		}
	}
}

static float rrc_taps[81];
static void rrc_init(void)
{
	if (rrc_taps[40] != 0) return;
	double a = 0.2, sum = 0, h[81];
	for (int i = -40; i <= 40; i++) {
		double t = i / (double)SPS, v;
		if (i == 0) v = 1 - a + 4 * a / M_PI;
		else if (fabs(fabs(4 * a * t) - 1) < 1e-9) v = a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
		else v = (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
		h[i + 40] = v; sum += v;
	}
	for (int i = 0; i < 81; i++) rrc_taps[i] = (float)(h[i] / sum);   /* unity gain at DC: levels unchanged */
}

void dmr_sample(dmr *d, float complex z, dmr_emit emit, void *user)
{
	cf y;
	if (!dfir_push(&d->dec, z, &y)) return;
	if (!dfir_push(&d->ch, y, &y)) return;
	cf dd = y * conjf(d->prev);
	d->prev = y;
	float f = atan2f(cimagf(dd), crealf(dd)) * d->pol;
	/* short low-pass (7 samples) ~ matched to the 4800 Bd pulse */
#ifndef DMR_BOXCAR
	/* matched filter: root raised cosine, alpha 0.2, +-4 symbols (the transmitter shapes with the same
	   filter, so together they are a raised cosine with no intersymbol interference at the symbol instants) */
	d->mf[d->mf_pos] = d->mf[d->mf_pos + 81] = f;
	if (++d->mf_pos == 81) d->mf_pos = 0;
	float v = 0;
	for (int i = 0; i < 81; i++) v += rrc_taps[i] * d->mf[d->mf_pos + i];
#else
	d->lp_sum += f - d->lp[d->lp_pos];
	d->lp[d->lp_pos] = f;
	if (++d->lp_pos == 7) d->lp_pos = 0;
	float v = d->lp_sum / 7;
#endif
	long n = d->n++;
	d->ring[n % RING] = v;

	/* scheduled voice bursts B-F */
	for (int ts = 0; ts < 2; ts++) {
		slotstate *s = &d->slot[ts];
		if (s->vleft > 0 && n >= s->vnext + 54 * SPS + 4) {
			voice_scheduled(d, ts, s->vnext);
			s->vnext += 288L * SPS;
			/* after F: keep going into the next superframe while the speech decodes cleanly (its burst A
			   sync, if detected, only refines the timing); a terminator or bad frames end it */
			if (--s->vleft == 0 && s->verr <= 6 && s->valid) { s->vleft = 6; s->vlast = s->vnext; }
		}
	}
	/* a scheduled burst whose last payload symbol has arrived */
	if (d->pending_at >= 0 && n >= d->pending_at + 54 * SPS + 4) {
		process_burst(d, d->pending_at, d->pending_pair, d->pending_sign, emit, user);
		d->pending_at = -1;
	}
	if (n < 24 * SPS + 12 * SPS || n < d->holdoff) return;

	/* sync correlation at this sample for each pattern pair (one ref per voice/data pair: sign tells them apart) */
	float amp = 0;
	for (int i = 0; i < 24; i++) amp += fabsf(at(d, n - (long)(23 - i) * SPS));
	if (amp < 1e-6f) return;
	float best = 0; int bp = -1, bsg = 0;
	for (int p = 0; p < NPAIR; p++) {
		if (d->bs && p >= 2) continue;        /* a base station carrier never uses the direct mode patterns */
		float c = 0;
		for (int i = 0; i < 24; i++) c += d->ref[p][i] * at(d, n - (long)(23 - i) * SPS);
		float sc = c / amp;                   /* 3.0 for a perfect, clean sync */
		if (fabsf(sc) > best) { best = fabsf(sc); bp = p; bsg = sc > 0 ? 1 : -1; }
	}
	if (d->cand_at < 0) {
		if (best > 2.55f) { d->cand_first = n; d->cand_at = n; d->cand_score = best; d->cand_pair = bp; d->cand_sign = bsg; memset(d->cand_hist, 0, sizeof d->cand_hist); d->cand_hist[0] = best; }
		return;
	}
	long k = n - d->cand_first;
	if (k < 32) d->cand_hist[k] = (bp == d->cand_pair) ? best : 0;
	if (bp == d->cand_pair && best > d->cand_score) { d->cand_score = best; d->cand_sign = bsg; }
	if (k < 16) return;
	/* the correlation is flat while the sampling point is anywhere inside the symbol's stable part:
	   take the middle of the plateau (>= 97 % of the peak), not its edge */
	int lo = -1, hi = -1;
	for (int i = 0; i < 16; i++) if (d->cand_hist[i] >= d->cand_score * 0.97f) { if (lo < 0) lo = i; hi = i; }
	long at_n = d->cand_first + (lo + hi) / 2;
	d->syncs++;
	if (d->pending_at < 0) { d->pending_at = at_n; d->pending_pair = d->cand_pair; d->pending_sign = d->cand_sign; }
	d->holdoff = at_n + 100 * SPS;       /* the next sync is a burst later (144 symbols on base station carriers) */
	d->cand_at = -1;
}
