/*
 * lrpt - Meteor-M LRPT weather satellite images. GPL-2.0-or-later
 *
 * Chain: RRC (alpha 0.6) -> Gardner timing -> Costas/FLL carrier -> soft bits ->
 * sync (convolutionally encoded 0x1ACFFC1D, 8 phase/mirror cases) -> Viterbi K=7 r=1/2
 * (G1 0x79, G2 0x5B) -> CADU sync -> CCSDS derandomize -> RS(255,223) x4 ->
 * VCDU / M_PDU packet reassembly -> MCU (JPEG-like 8x8 blocks, standard tables) -> image.
 * Protocol details cross-checked against dbdexter-dev/meteor_decode and meteor_demod (MIT).
 */
#include "lrpt.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>

#define SYM 72000.0
#define NTAP 41
#define NCHAIN 3
#define TB 192                       /* Viterbi traceback memory (steps) */
#define TB_OUT 64                    /* bits released per traceback */
#define CADU_BITS 8192
#define MAXROWS (8 * 1400)

/* ================================================================ Reed-Solomon (CCSDS) */

static uint8_t gexp[512], glog[256];
static uint8_t rs_gen[33];
static int rs_ready;

static uint8_t gmul(uint8_t a, uint8_t b) { return (a && b) ? gexp[glog[a] + glog[b]] : 0; }

static void rs_init(void)
{
	if (rs_ready) return;
	int x = 1;
	for (int i = 0; i < 255; i++) { gexp[i] = (uint8_t)x; glog[x] = (uint8_t)i; x <<= 1; if (x & 0x100) x ^= 0x187; }
	for (int i = 255; i < 512; i++) gexp[i] = gexp[i - 255];
	/* g(x) = prod (x - gamma^(112+i)), gamma = alpha^11; rs_gen[0] = highest power */
	uint8_t g[33] = { 1 };
	int deg = 0;
	for (int i = 0; i < 32; i++) {
		uint8_t r = gexp[(11 * (112 + i)) % 255];
		uint8_t ng[33] = { 0 };
		for (int k = 0; k <= deg; k++) { ng[k] ^= g[k]; ng[k + 1] ^= gmul(g[k], r); }
		deg++;
		memcpy(g, ng, sizeof g);
	}
	memcpy(rs_gen, g, sizeof g);
	rs_ready = 1;
}

void lrpt_rs_encode(const uint8_t *d, uint8_t *p)
{
	rs_init();
	uint8_t r[32] = { 0 };
	for (int i = 0; i < 223; i++) {
		uint8_t fb = d[i] ^ r[0];
		memmove(r, r + 1, 31); r[31] = 0;
		if (fb) for (int k = 0; k < 32; k++) r[k] ^= gmul(fb, rs_gen[k + 1]);
	}
	memcpy(p, r, 32);
}

/* array index 0 = highest power; gamma^(112..143) roots */
int lrpt_rs_decode(uint8_t *c)
{
	rs_init();
	uint8_t S[32];
	int any = 0;
	for (int i = 0; i < 32; i++) {
		uint8_t r = gexp[(11 * (112 + i)) % 255], s = 0;
		for (int k = 0; k < 255; k++) s = gmul(s, r) ^ c[k];
		S[i] = s; any |= s;
	}
	if (!any) return 0;
	/* Berlekamp-Massey */
	uint8_t L[33] = { 1 }, B[33] = { 1 }, T[33];
	int l = 0, m = 1;
	uint8_t b = 1;
	for (int n = 0; n < 32; n++) {
		uint8_t d = S[n];
		for (int i = 1; i <= l; i++) d ^= gmul(L[i], S[n - i]);
		if (!d) { m++; continue; }
		memcpy(T, L, sizeof T);
		uint8_t coef = gexp[(glog[d] + 255 - glog[b]) % 255];
		for (int i = 0; i + m <= 32; i++) L[i + m] ^= gmul(coef, B[i]);
		if (2 * l <= n) { l = n + 1 - l; memcpy(B, T, sizeof B); b = d; m = 1; } else m++;
	}
	if (l > 16) return -1;
	/* error positions: locator X = gamma^(254-k); Lambda(X^-1) = 0 */
	int pos[16], np = 0;
	uint8_t Xinv[16];
	for (int k = 0; k < 255; k++) {
		int e = (11 * (254 - k)) % 255;                       /* log of X */
		uint8_t xi = gexp[(255 - e) % 255], v = 0;
		for (int i = l; i >= 0; i--) v = gmul(v, xi) ^ L[i];
		if (!v) { if (np == 16) return -1; pos[np] = k; Xinv[np] = xi; np++; }
	}
	if (np != l) return -1;
	/* Omega = S(x) Lambda(x) mod x^32 */
	uint8_t O[32] = { 0 };
	for (int i = 0; i < 32; i++) for (int j = 0; j <= l && j <= i; j++) O[i] ^= gmul(S[i - j], L[j]);
	for (int t = 0; t < np; t++) {
		uint8_t xi = Xinv[t], num = 0, den = 0;
		for (int i = 31; i >= 0; i--) num = gmul(num, xi) ^ O[i];
		/* Lambda'(x) = sum over odd i of L[i] x^(i-1) */
		for (int i = l | 1; i >= 1; i -= 2) if (i <= l) { uint8_t pw = 1; for (int k = 0; k < i - 1; k++) pw = gmul(pw, xi); den ^= gmul(L[i], pw); }
		if (!den) return -1;
		/* Forney with first root 112: e = X^(1-112) * Omega(X^-1) / Lambda'(X^-1) */
		int lx = (255 - glog[xi]) % 255;                       /* log X */
		int lp = ((1 - 112) * lx) % 255; if (lp < 0) lp += 255;
		uint8_t ev = gmul(gexp[lp], gexp[(glog[num] + 255 - glog[den]) % 255]);
		if (num == 0) ev = 0;
		c[pos[t]] ^= ev;
	}
	return np;
}

void lrpt_pn(uint8_t *seq, int n)
{
	uint8_t st = 0xFF;
	for (int i = 0; i < n; i++) {
		uint8_t v = 0;
		for (int j = 0; j < 8; j++) {
			uint8_t nb = ((st >> 7) ^ (st >> 5) ^ (st >> 3) ^ st) & 1;
			v = (uint8_t)((v << 1) | (st & 1));
			st = (uint8_t)((st >> 1) | (nb << 7));
		}
		seq[i] = v;
	}
}

/* ================================================================ JPEG-like MCU decoding */

static const uint8_t ZZ[64] = { 0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
	35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };
static const uint8_t QT[64] = { 16,11,10,16,24,40,51,61, 12,12,14,19,26,58,60,55, 14,13,16,24,40,57,69,56, 14,17,22,29,51,87,80,62,
	18,22,37,56,68,109,103,77, 24,35,55,64,81,104,113,92, 49,64,78,87,103,121,120,101, 72,92,95,98,112,100,103,99 };
static const uint8_t AC_BITS[17] = { 0, 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125 };
static const uint8_t AC_VAL[162] = { 1,2,3,0,4,17,5,18,33,49,65,6,19,81,97,7,34,113,20,50,129,145,161,8,35,66,177,193,21,82,209,240,
	36,51,98,114,130,9,10,22,23,24,25,26,37,38,39,40,41,42,52,53,54,55,56,57,58,67,68,69,70,71,72,73,74,83,84,85,86,87,88,89,90,
	99,100,101,102,103,104,105,106,115,116,117,118,119,120,121,122,131,132,133,134,135,136,137,138,146,147,148,149,150,151,152,153,
	154,162,163,164,165,166,167,168,169,170,178,179,180,181,182,183,184,185,186,194,195,196,197,198,199,200,201,202,210,211,212,
	213,214,215,216,217,218,225,226,227,228,229,230,231,232,233,234,241,242,243,244,245,246,247,248,249,250 };
static const uint8_t DC_BITS[17] = { 0, 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0 };   /* standard luminance DC */

typedef struct { const uint8_t *p; int n, bit; } bitrd;
static int getb(bitrd *r)
{
	if (r->bit >= r->n * 8) { r->bit++; return 0; }
	int v = (r->p[r->bit >> 3] >> (7 - (r->bit & 7))) & 1;
	r->bit++;
	return v;
}
static int getn(bitrd *r, int n) { int v = 0; while (n--) v = (v << 1) | getb(r); return v; }
static int extend(int v, int cat) { return cat == 0 ? 0 : (v < (1 << (cat - 1)) ? v - (1 << cat) + 1 : v); }

/* canonical Huffman decode; returns symbol index or -1 */
static int huff(bitrd *r, const uint8_t *bitsn, int nval)
{
	int code = 0, first = 0, idx = 0;
	for (int len = 1; len <= 16; len++) {
		code = (code << 1) | getb(r);
		int cnt = bitsn[len];
		if (code - first < cnt) { int k = idx + code - first; return k < nval ? k : -1; }
		idx += cnt; first = (first + cnt) << 1;
	}
	return -1;
}

static float idct_cos[8][8];
static void idct_init(void)
{
	static int done;
	if (done) return;
	for (int x = 0; x < 8; x++) for (int u = 0; u < 8; u++) idct_cos[x][u] = (float)((u ? 1.0 : M_SQRT1_2) * cos((2 * x + 1) * u * M_PI / 16));
	done = 1;
}

/* 14 blocks from one packet; out[block][row][col] */
static int decode_mcus(const uint8_t *data, int len, int q, uint8_t out[14][8][8])
{
	idct_init();
	if (q <= 0) q = 1;
	int ratio = q < 50 ? 5000 / q : 200 - 2 * q;
	int qt[64];
	for (int i = 0; i < 64; i++) { int v = ((QT[i] * ratio / 50) + 1) / 2; qt[i] = v < 1 ? 1 : v; }
	bitrd r = { data, len, 0 };
	int dc = 0;
	for (int b = 0; b < 14; b++) {
		float F[64] = { 0 };
		int cat = huff(&r, DC_BITS, 12);
		if (cat < 0 || cat > 11) return b;
		dc += extend(getn(&r, cat), cat);
		F[0] = (float)(dc * qt[0]);
		for (int k = 1; k < 64;) {
			int s = huff(&r, AC_BITS, 162);
			if (s < 0) return b;
			int v = AC_VAL[s];
			if (v == 0) break;                           /* EOB */
			int run = v >> 4, size = v & 15;
			k += run;
			if (k > 63) return b;
			int c = extend(getn(&r, size), size);
			F[ZZ[k]] = (float)(c * qt[ZZ[k]]);
			k++;
		}
		if (r.bit > len * 8 + 16) return b;
		float tmp[8][8];
		for (int y = 0; y < 8; y++) for (int u = 0; u < 8; u++) {
			float s = 0;
			for (int v = 0; v < 8; v++) s += idct_cos[y][v] * F[v * 8 + u];
			tmp[y][u] = s;
		}
		for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
			float s = 0;
			for (int u = 0; u < 8; u++) s += idct_cos[x][u] * tmp[y][u];
			int p = (int)lroundf(s / 4 + 128);
			out[b][y][x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
		}
	}
	return 14;
}

/* ================================================================ demodulator chain */

typedef struct {
	int mode;                       /* 0 QPSK, 1 OQPSK I leads, 2 OQPSK Q leads */
	float hi[NTAP], hq[NTAP];
	float complex x[2 * NTAP];
	int xp;
	float complex y[8];             /* filtered samples (interp history) */
	long n;
	double t;                       /* next half-symbol strobe, in samples */
	double sps;
	int half;
	float complex mid, last;
	float agc;
	/* carrier */
	double ph, w;
	float complex prev4;
	float lock;
	/* sync / bits */
	uint64_t hreg[8];
	float complex symhist[128];
	int nsym_hist;
	int locked, variant, parity, frames_since;
	/* viterbi */
	float pm[64];
	uint64_t dec[TB];
	int dpos, dcount;
	float pend;                     /* first soft bit of a pair */
	int have_pend;
	/* decoded bits -> CADU */
	uint32_t asmreg;
	int in_frame, fbits;
	long since_asm;
	uint8_t frame[1020];
	unsigned frames_ok, frames_bad;
} chain;

struct lrpt {
	uint32_t freq;
	double fs;
	chain ch[NCHAIN];
	int best;
	uint8_t pn[1020];
	uint64_t pattern, mask;
	/* packet assembly */
	uint8_t pkt[2100];
	int plen, pneed, psync;
	unsigned last_vc;
	int have_vc;
	unsigned packets;
	/* images */
	int apid[LRPT_CHANNELS];
	uint8_t *img[LRPT_CHANNELS];
	int rows[LRPT_CHANNELS];
	long key0;
	int have_key;
	long seq_unwrap, last_seq;
	int have_seq;
	/* output */
	lrpt_emit emit;
	void *user;
	double last_report;
	int announced_lock;
};

static int parity64(uint64_t v) { return __builtin_parityll(v); }

static void conv_bits(uint32_t word, uint64_t *out)            /* encoder from state 0 */
{
	int st = 0;
	uint64_t o = 0;
	for (int i = 31; i >= 0; i--) {
		int b = (word >> i) & 1;
		int reg = (b << 6) | st;
		o = (o << 2) | (uint64_t)(parity64(reg & 0x79) << 1 | parity64(reg & 0x5B));
		st = reg >> 1;
	}
	*out = o;
}

static double rrc(double x, double a)
{
	if (fabs(x) < 1e-9) return 1 - a + 4 * a / M_PI;
	if (fabs(fabs(4 * a * x) - 1) < 1e-6) return a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
	return (sin(M_PI * x * (1 - a)) + 4 * a * x * cos(M_PI * x * (1 + a))) / (M_PI * x * (1 - (4 * a * x) * (4 * a * x)));
}

static void chain_init(chain *c, int mode, double fs)
{
	memset(c, 0, sizeof *c);
	c->mode = mode;
	c->sps = fs / SYM;
	double ctr = (NTAP - 1) / 2.0, d = c->sps / 2;
	/* OQPSK: delay the leading rail by half a symbol so both rails are sampled together */
	double di = mode == 1 ? d : 0, dq = mode == 2 ? d : 0;
	double si = 0, sq = 0;
	for (int i = 0; i < NTAP; i++) {
		c->hi[i] = (float)rrc((i - ctr - di + (mode ? d / 2 : 0)) / c->sps, 0.6);
		c->hq[i] = (float)rrc((i - ctr - dq + (mode ? d / 2 : 0)) / c->sps, 0.6);
		si += c->hi[i]; sq += c->hq[i];
	}
	for (int i = 0; i < NTAP; i++) { c->hi[i] /= (float)si; c->hq[i] /= (float)sq; }
	c->t = c->sps;
	c->agc = 1;
	for (int s = 0; s < 64; s++) c->pm[s] = 0;
}

/* Farrow cubic interpolation of the filtered stream at fractional sample position */
static float complex interp(const chain *c, double pos)
{
	long i = (long)floor(pos);
	float mu = (float)(pos - i);
	float complex ym1 = c->y[(i - 1) & 7], y0 = c->y[i & 7], y1 = c->y[(i + 1) & 7], y2 = c->y[(i + 2) & 7];
	float complex a3 = (y2 - ym1) / 6 + (y0 - y1) / 2, a1 = y1 - y0 / 2 - ym1 / 3 - y2 / 6, a2 = (ym1 + y1) / 2 - y0;
	return ((a3 * mu + a2) * mu + a1) * mu + y0;
}

static float complex variant_apply(float complex s, int v)
{
	if (v & 4) s = conjf(s);
	for (int r = 0; r < (v & 3); r++) s *= I;
	return s;
}

static void deliver_frame(lrpt *l, chain *c);

static void vit_bitpair(lrpt *l, chain *c, float s1, float s2)
{
	float npm[64];
	uint64_t d = 0;
	for (int ns = 0; ns < 64; ns++) {
		int b = ns >> 5;
		float best = -1e30f; int bx = 0;
		for (int x = 0; x < 2; x++) {
			int s = ((ns << 1) & 63) | x;
			int reg = (b << 6) | s;
			int o1 = __builtin_parity(reg & 0x79), o2 = __builtin_parity(reg & 0x5B);
			float m = c->pm[s] + (o1 ? s1 : -s1) + (o2 ? s2 : -s2);
			if (m > best) { best = m; bx = x; }
		}
		npm[ns] = best;
		if (bx) d |= 1ull << ns;
	}
	float mx = npm[0];
	for (int s = 1; s < 64; s++) if (npm[s] > mx) mx = npm[s];
	for (int s = 0; s < 64; s++) c->pm[s] = npm[s] - mx;
	c->dec[c->dpos] = d;
	c->dpos = (c->dpos + 1) % TB;
	if (++c->dcount < TB) return;
	if ((c->dcount - TB) % TB_OUT) return;
	/* trace back from the best state, release the oldest TB_OUT bits */
	int s = 0;
	for (int k = 1; k < 64; k++) if (c->pm[k] == 0) { s = k; break; }
	uint8_t out[TB];
	int p = c->dpos;
	for (int k = TB - 1; k >= 0; k--) {
		p = (p + TB - 1) % TB;
		out[k] = (uint8_t)(s >> 5);
		int x = (int)((c->dec[p] >> s) & 1);
		s = ((s << 1) & 63) | x;
	}
	for (int k = 0; k < TB_OUT; k++) {
		int bit = out[k];
		c->since_asm++;
		if (c->in_frame) {
			int i = c->fbits >> 3;
			c->frame[i] = (uint8_t)((c->frame[i] << 1) | bit);
			if (++c->fbits == 1020 * 8) { c->in_frame = 0; deliver_frame(l, c); c->asmreg = 0; }
			continue;
		}
		c->asmreg = (c->asmreg << 1) | (uint32_t)bit;
		if (__builtin_popcount(c->asmreg ^ 0x1ACFFC1Du) <= 3 && c->since_asm > 31) {
			c->in_frame = 1; c->fbits = 0; c->since_asm = 0;
			memset(c->frame, 0, sizeof c->frame);
		}
	}
	if (c->since_asm > 3 * CADU_BITS) { c->locked = 0; c->since_asm = 0; c->in_frame = 0; }
}

static void soft_bit(lrpt *l, chain *c, float v)
{
	if (!c->have_pend) { c->pend = v; c->have_pend = 1; return; }
	c->have_pend = 0;
	vit_bitpair(l, c, c->pend, v);
}

static void start_lock(lrpt *l, chain *c, int v, int bitpos_from_end)
{
	/* replay the buffered symbols through the chosen variant, starting at the sync word */
	c->locked = 1; c->variant = v;
	c->have_pend = 0; c->dcount = 0; c->dpos = 0; c->in_frame = 0; c->asmreg = 0; c->since_asm = 0;
	for (int s = 0; s < 64; s++) c->pm[s] = 0;
	int nbits = 64 + bitpos_from_end;                 /* bits from the start of the encoded ASM to now */
	int nsy = (nbits + 1) / 2;
	int skip = nsy * 2 - nbits;                       /* 1 if the sync starts on a Q bit */
	if (nsy > c->nsym_hist) return;
	for (int k = nsy; k >= 1; k--) {
		float complex s = variant_apply(c->symhist[(c->nsym_hist - k) & 127], v);
		float a = crealf(s), b = cimagf(s);
		if (skip) { skip = 0; soft_bit(l, c, b); continue; }
		soft_bit(l, c, a); soft_bit(l, c, b);
	}
}

static void symbol(lrpt *l, chain *c, float complex s)
{
	float m = cabsf(s);
	c->agc += (m - c->agc) * 0.002f;
	s /= (c->agc + 1e-12f);
	/* carrier: FLL from 4th power (frequency), Costas (phase) */
	float complex s2 = s * s, s4 = s2 * s2;
	float df = cargf(s4 * conjf(c->prev4)) / 4;
	c->prev4 = s4;
	float pe = (crealf(s) > 0 ? cimagf(s) : -cimagf(s)) - (cimagf(s) > 0 ? crealf(s) : -crealf(s));
	float coh = crealf(-s4) / (cabsf(s4) + 1e-9f);   /* 1 when on the QPSK points */
	c->lock += (coh - c->lock) * 0.001f;
	double sps = c->sps;
	if (c->lock < 0.4f) c->w += df / sps * 0.003;    /* acquisition */
	c->w += pe / sps * 0.0004;
	c->ph += pe * 0.03;
	/* soft bits */
	c->symhist[c->nsym_hist & 127] = s;
	c->nsym_hist++;
	if (c->locked) {
		float complex v = variant_apply(s, c->variant);
		soft_bit(l, c, crealf(v)); soft_bit(l, c, cimagf(v));
		return;
	}
	/* search the encoded sync word in each of the 8 phase/mirror cases, at both bit offsets */
	for (int v = 0; v < 8; v++) {
		float complex t = variant_apply(s, v);
		for (int k = 0; k < 2; k++) {
			int bit = (k == 0 ? crealf(t) : cimagf(t)) > 0;
			c->hreg[v] = (c->hreg[v] << 1) | (uint64_t)bit;
			if (c->nsym_hist > 40 && __builtin_popcountll((c->hreg[v] ^ l->pattern) & l->mask) <= 4) {
				start_lock(l, c, v, k == 0 ? 1 : 0);
				return;
			}
		}
	}
}

static void chain_sample(lrpt *l, chain *c, float complex z)
{
	c->ph += c->w;
	if (c->ph > M_PI) c->ph -= 2 * M_PI; else if (c->ph < -M_PI) c->ph += 2 * M_PI;
	z *= cosf((float)-c->ph) + I * sinf((float)-c->ph);
	c->x[c->xp] = c->x[c->xp + NTAP] = z;
	if (++c->xp == NTAP) c->xp = 0;
	const float complex *x = c->x + c->xp;
	float ai = 0, aq = 0;
	for (int i = 0; i < NTAP; i++) { ai += crealf(x[i]) * c->hi[i]; aq += cimagf(x[i]) * c->hq[i]; }
	c->n++;
	c->y[c->n & 7] = ai + I * aq;
	while (c->t <= (double)c->n - 2) {
		float complex v = interp(c, c->t);
		if (c->half) {
			float e = crealf((v - c->last) * conjf(c->mid)) / (c->agc * c->agc + 1e-12f);
			if (e > 1) e = 1; else if (e < -1) e = -1;
			c->last = v;
			symbol(l, c, v);
			c->t += c->sps / 2 - 0.15 * e;
		} else {
			c->mid = v;
			c->t += c->sps / 2;
		}
		c->half ^= 1;
		if (c->t < c->n - 6) c->t = c->n;
	}
}

/* ================================================================ frames, packets, images */

static void put_line_strip(lrpt *l, int ch, long line, int mcu, uint8_t blk[14][8][8])
{
	if (line < 0 || line * 8 + 8 > MAXROWS) return;
	int need = (int)line * 8 + 8;
	if (need > l->rows[ch]) {
		uint8_t *n = realloc(l->img[ch], (size_t)need * LRPT_WIDTH);
		if (!n) return;
		memset(n + (size_t)l->rows[ch] * LRPT_WIDTH, 0, (size_t)(need - l->rows[ch]) * LRPT_WIDTH);
		l->img[ch] = n; l->rows[ch] = need;
	}
	for (int b = 0; b < 14; b++) {
		int x0 = (mcu + b) * 8;
		if (x0 + 8 > LRPT_WIDTH) break;
		for (int y = 0; y < 8; y++) memcpy(l->img[ch] + (size_t)(line * 8 + y) * LRPT_WIDTH + x0, blk[b][y], 8);
	}
}

static void packet(lrpt *l, const uint8_t *p, int n)
{
	l->packets++;
	int apid = ((p[0] & 7) << 8) | p[1];
	int seq = ((p[2] & 0x3F) << 8) | p[3];
	if (apid < 64 || apid > 69 || n < 6 + 14 + 1) return;
	const uint8_t *d = p + 6;
	int mcu = d[8], q = d[13];
	if (mcu % 14 || mcu > 182) return;
	/* unwrap the 14-bit packet counter shared by all channels */
	if (!l->have_seq) { l->seq_unwrap = seq; l->have_seq = 1; }
	else { int dlt = (seq - (int)(l->last_seq & 0x3FFF) + 16384) % 16384; l->seq_unwrap += dlt; }
	l->last_seq = seq;
	long key = l->seq_unwrap - mcu / 14;              /* counter of this line's first packet */
	if (!l->have_key) { l->key0 = key; l->have_key = 1; }
	long line = lround((double)(key - l->key0) / 43.0);
	int ch = -1;
	for (int i = 0; i < LRPT_CHANNELS; i++) if (l->apid[i] == apid) ch = i;
	if (ch < 0) for (int i = 0; i < LRPT_CHANNELS; i++) if (l->apid[i] < 0) { l->apid[i] = apid; ch = i; break; }
	if (ch < 0) return;
	uint8_t blk[14][8][8];
	memset(blk, 0, sizeof blk);
	int got = decode_mcus(d + 14, n - 6 - 14, q, blk);
	if (got == 0) return;
	put_line_strip(l, ch, line, mcu, blk);
}

static void vcdu(lrpt *l, const uint8_t *f)
{
	int vcid = f[1] & 0x3F;
	if (vcid == 0 || (f[0] >> 6) == 0) return;            /* fill / invalid */
	unsigned cnt = ((unsigned)f[2] << 16) | ((unsigned)f[3] << 8) | f[4];
	if (l->have_vc && cnt != ((l->last_vc + 1) & 0xFFFFFF)) l->psync = 0;   /* frame lost: drop the partial packet */
	l->last_vc = cnt; l->have_vc = 1;
	int fhp = ((f[8] & 7) << 8) | f[9];
	const uint8_t *d = f + 10;
	int i = 0;
	if (!l->psync) {
		if (fhp == 0x7FF || fhp >= 882) return;
		i = fhp; l->plen = 0; l->psync = 1;
	}
	while (i < 882) {
		if (l->plen < 6) {
			l->pkt[l->plen++] = d[i++];
			if (l->plen == 6) {
				l->pneed = 6 + (((int)l->pkt[4] << 8) | l->pkt[5]) + 1;
				if (l->pneed > (int)sizeof l->pkt) { l->psync = 0; return; }
			}
			continue;
		}
		int k = l->pneed - l->plen;
		if (k > 882 - i) k = 882 - i;
		memcpy(l->pkt + l->plen, d + i, (size_t)k);
		l->plen += k; i += k;
		if (l->plen == l->pneed) { packet(l, l->pkt, l->plen); l->plen = 0; }
	}
}

static void deliver_frame(lrpt *l, chain *c)
{
	uint8_t f[1020];
	for (int i = 0; i < 1020; i++) f[i] = c->frame[i] ^ l->pn[i];
#ifdef LRPT_DEBUG
	fprintf(stderr, "chain %d frame:", (int)(c - l->ch)); for (int i = 0; i < 12; i++) fprintf(stderr, " %02X", f[i]); fprintf(stderr, "\n");
#endif
	/* RS: 4 interleaved codewords */
	for (int k = 0; k < 4; k++) {
		uint8_t blk[255];
		for (int j = 0; j < 255; j++) blk[j] = f[j * 4 + k];
		if (lrpt_rs_decode(blk) < 0) { c->frames_bad++; if ((int)(c - l->ch) == l->best) l->psync = 0; return; }
		for (int j = 0; j < 255; j++) f[j * 4 + k] = blk[j];
	}
	c->frames_ok++;
	int idx = (int)(c - l->ch);
	if (l->best < 0 || l->ch[l->best].frames_ok + 2 < c->frames_ok) l->best = idx;
	if (idx != l->best) return;
	vcdu(l, f);
}

/* ================================================================ API */

lrpt *lrpt_new(uint32_t freq, double fs)
{
	lrpt *l = calloc(1, sizeof *l);
	if (!l) return NULL;
	l->freq = freq; l->fs = fs;
	for (int i = 0; i < NCHAIN; i++) chain_init(&l->ch[i], i, fs);
	l->best = -1;
	lrpt_pn(l->pn, 1020);
	conv_bits(0x1ACFFC1Du, &l->pattern);
	l->mask = (1ull << 52) - 1;                       /* first 12 encoded bits depend on the previous frame */
	for (int i = 0; i < LRPT_CHANNELS; i++) l->apid[i] = -1;
	l->last_report = -1e9;
	rs_init();
	return l;
}

void lrpt_free(lrpt *l)
{
	if (!l) return;
	for (int i = 0; i < LRPT_CHANNELS; i++) free(l->img[i]);
	free(l);
}

static void report(lrpt *l)
{
	double now = (double)time(NULL);
	lrpt_status st;
	lrpt_get_status(l, &st);
	if (st.locked && !l->announced_lock) {
		l->announced_lock = 1;
	} else if (now - l->last_report < 30) return;
	l->last_report = now;
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = now; it.kind = SDR_IT_LOG; it.v3 = (double)l->freq;
	int maxr = 0;
	for (int i = 0; i < LRPT_CHANNELS; i++) if (st.rows[i] > maxr) maxr = st.rows[i];
	static const char *mn[3] = { "QPSK", "OQPSK", "OQPSK" };
	snprintf(it.title, sizeof it.title, "Meteor LRPT");
	snprintf(it.text, sizeof it.text, "Meteor signal %s: %u good frames, %u lost, image %d lines, %s, offset %.1f kHz",
	         st.locked ? "decoding" : "searching", st.frames_ok, st.frames_bad, maxr, st.mode >= 0 ? mn[st.mode] : "-", st.freq_offset_hz / 1000);
	if (l->emit) l->emit(l->user, &it);
}

void lrpt_sample(lrpt *l, float complex z, lrpt_emit emit, void *user)
{
	l->emit = emit; l->user = user;
	for (int i = 0; i < NCHAIN; i++) {
		if (l->best >= 0 && i != l->best && l->ch[l->best].frames_ok > 20) continue;   /* a chain has won */
		chain_sample(l, &l->ch[i], z);
	}
	static unsigned tick;
	if ((++tick & 0x3FFF) == 0) report(l);
}

void lrpt_get_status(const lrpt *l, lrpt_status *st)
{
	memset(st, 0, sizeof *st);
	st->mode = l->best;
	const chain *c = l->best >= 0 ? &l->ch[l->best] : &l->ch[0];
	st->locked = l->best >= 0 && c->locked;
	for (int i = 0; i < NCHAIN; i++) { st->frames_ok += l->ch[i].frames_ok; st->frames_bad += l->ch[i].frames_bad; }
	if (l->best >= 0) { st->frames_ok = c->frames_ok; st->frames_bad = c->frames_bad; }
	st->packets = l->packets;
	st->freq_offset_hz = c->w * l->fs / (2 * M_PI);
	for (int i = 0; i < LRPT_CHANNELS; i++) { st->apid[i] = l->apid[i]; st->rows[i] = l->rows[i]; }
}

int lrpt_copy_channel(const lrpt *l, int ch, uint8_t *dst, int max_rows)
{
	if (ch < 0 || ch >= LRPT_CHANNELS || !l->img[ch]) return 0;
	int r = l->rows[ch] < max_rows ? l->rows[ch] : max_rows;
	memcpy(dst, l->img[ch], (size_t)r * LRPT_WIDTH);
	return r;
}
