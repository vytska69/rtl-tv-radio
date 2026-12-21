/*
 * lte - LTE downlink cell scanner for RTL-SDR (broadcast cell information only). GPL-3.0-or-later
 * See lte.h. Written from 3GPP TS 36.211 (6.6 PBCH, 6.10.1 CRS, 6.11 sync signals, 7.2 Gold
 * sequence), TS 36.212 (5.1.1 CRC, 5.1.3.1 tail-biting convolutional code, 5.1.4.2 rate matching,
 * 5.3.1 BCH) and TS 36.331 (MasterInformationBlock).
 */
#include "lte.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <complex.h>
#include <stdio.h>

#pragma STDC CX_LIMITED_RANGE ON   /* plain complex multiply (no NaN/Inf recovery via __mulsc3) */
typedef float complex cf;

#define FS        1920000
#define NFFT      128
#define SLOT      960
#define HALF      9600
#define FRAME     19200
#define BLOCK     57600          /* 30 ms analysis block */
#define NHALF     5              /* half-frames accumulated in the PSS search */
#define DEC_TAPS  31
#define NCRS      12             /* CRS per port per symbol in 6 RBs */
#define MAXFR     8              /* PBCH frames kept per cell for soft combining */
#define MAXCAND   12
#define COH_MIN   0.45           /* SSS coherence that makes a cell reportable without MIB */
#define Z_MIN     4.0            /* SSS z-score that makes a candidate worth a PBCH attempt */

const int lte_scan_offsets[6] = { -300000, -200000, -100000, 0, 100000, 200000 };

/* ---------------------------------------------------------------- tables */
static cf pss_f[3][62];             /* PSS in frequency (n = 0..61) */
static cf pss_t128[3][NFFT];        /* full-rate time replica, unit energy */
static cf pss_t64[3][64];           /* half-rate time replica, unit energy */
static float pss64_re[3][64], pss64_im[3][64];
static float dec_h[DEC_TAPS];
static signed char sss_tab[168][3][2][62];   /* [nid1][nid2][subframe 0/5][n] = +-1 */
static float sss_ft[3][2][62][168];         /* the same, transposed for vectorised correlation */
static short rm_map[1920];          /* PBCH e-index -> coded bit (stream*40 + k), normal CP */
static int tables_done;
static int lte_dbg;                 /* LTE_DEBUG set in the environment: candidate traces on stderr */

static int re_bin(int k) { int f = k < 36 ? k - 36 : k - 35; return (f + NFFT) & (NFFT - 1); }

static void fft(cf *x, int n, int inv)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) { cf t = x[i]; x[i] = x[j]; x[j] = t; }
	}
	for (int len = 2; len <= n; len <<= 1) {
		double a = (inv ? 2 : -2) * M_PI / len;
		cf w = (cf)(cos(a) + I * sin(a));
		for (int i = 0; i < n; i += len) {
			cf u = 1;
			for (int j = 0; j < len / 2; j++) {
				cf p = x[i + j], q = x[i + j + len / 2] * u;
				x[i + j] = p + q; x[i + j + len / 2] = p - q;
				u *= w;
			}
		}
	}
}

/* 36.211 7.2 length-31 Gold sequence */
static void gold(uint32_t cinit, unsigned char *c, int len)
{
	enum { NC = 1600 };
	int tot = NC + len + 31;
	unsigned char *x1 = calloc(tot, 1), *x2 = calloc(tot, 1);
	x1[0] = 1;
	for (int i = 0; i < 31; i++) x2[i] = (cinit >> i) & 1;
	for (int n = 0; n + 31 < tot; n++) {
		x1[n + 31] = (x1[n + 3] + x1[n]) & 1;
		x2[n + 31] = (x2[n + 3] + x2[n + 2] + x2[n + 1] + x2[n]) & 1;
	}
	for (int n = 0; n < len; n++) c[n] = x1[n + NC] ^ x2[n + NC];
	free(x1); free(x2);
}

static void m_seq(int taps_mask, int *out)   /* x(i+5) = sum of x(i+t) for t in mask; init 00001 */
{
	int x[31 + 5] = { 0, 0, 0, 0, 1 };
	for (int i = 0; i + 5 < 31 + 5; i++) {
		int s = 0;
		for (int t = 0; t < 5; t++) if (taps_mask & (1 << t)) s += x[i + t];
		x[i + 5] = s & 1;
	}
	for (int i = 0; i < 31; i++) out[i] = 1 - 2 * x[i];
}

static void init_tables(void)
{
	if (tables_done) return;
	lte_dbg = getenv("LTE_DEBUG") != NULL;
	static const int root[3] = { 25, 29, 34 };
	for (int r = 0; r < 3; r++) {
		for (int n = 0; n < 62; n++) {
			double m = n < 31 ? (double)n * (n + 1) : (double)(n + 1) * (n + 2);
			double ph = -M_PI * root[r] * m / 63.0;
			pss_f[r][n] = (cf)(cos(ph) + I * sin(ph));
		}
		cf a[NFFT] = { 0 }, b[64] = { 0 };
		for (int n = 0; n < 62; n++) {
			int f = n < 31 ? n - 31 : n - 30;
			a[(f + NFFT) & (NFFT - 1)] = pss_f[r][n];
			b[(f + 64) & 63] = pss_f[r][n];
		}
		fft(a, NFFT, 1); fft(b, 64, 1);
		double ea = 0, eb = 0;
		for (int i = 0; i < NFFT; i++) ea += crealf(a[i] * conjf(a[i]));
		for (int i = 0; i < 64; i++) eb += crealf(b[i] * conjf(b[i]));
		for (int i = 0; i < NFFT; i++) pss_t128[r][i] = a[i] / (float)sqrt(ea);
		for (int i = 0; i < 64; i++) {
			pss_t64[r][i] = b[i] / (float)sqrt(eb);
			pss64_re[r][i] = crealf(pss_t64[r][i]); pss64_im[r][i] = cimagf(pss_t64[r][i]);
		}
	}
	/* decimation lowpass: Hamming-windowed sinc, cutoff 480 kHz at 1.92 MS/s */
	double s = 0;
	for (int i = 0; i < DEC_TAPS; i++) {
		double t = i - (DEC_TAPS - 1) / 2.0;
		double v = t == 0 ? 0.5 : sin(M_PI * 0.5 * t) / (M_PI * t);
		v *= 0.54 - 0.46 * cos(2 * M_PI * i / (DEC_TAPS - 1));
		if (fabs(v) < 1e-12) v = 0;
		dec_h[i] = (float)v; s += v;
	}
	for (int i = 0; i < DEC_TAPS; i++) dec_h[i] /= (float)s;
	/* SSS 36.211 6.11.2.1 */
	int st[31], ct[31], zt[31];
	m_seq((1 << 2) | 1, st);                       /* x(i+5) = x(i+2) + x(i) */
	m_seq((1 << 3) | 1, ct);                       /* x(i+5) = x(i+3) + x(i) */
	m_seq((1 << 4) | (1 << 2) | (1 << 1) | 1, zt); /* x(i+5) = x(i+4)+x(i+2)+x(i+1)+x(i) */
	for (int n1 = 0; n1 < 168; n1++) {
		int qp = n1 / 30, q = (n1 + qp * (qp + 1) / 2) / 30;
		int mp = n1 + q * (q + 1) / 2, m0 = mp % 31, m1 = (m0 + mp / 31 + 1) % 31;
		for (int n2 = 0; n2 < 3; n2++)
			for (int n = 0; n < 31; n++) {
				int s0 = st[(n + m0) % 31], s1 = st[(n + m1) % 31];
				int c0 = ct[(n + n2) % 31], c1 = ct[(n + n2 + 3) % 31];
				int z0 = zt[(n + (m0 % 8)) % 31], z1 = zt[(n + (m1 % 8)) % 31];
				sss_tab[n1][n2][0][2 * n] = (signed char)(s0 * c0);
				sss_tab[n1][n2][0][2 * n + 1] = (signed char)(s1 * c1 * z0);
				sss_tab[n1][n2][1][2 * n] = (signed char)(s1 * c0);
				sss_tab[n1][n2][1][2 * n + 1] = (signed char)(s0 * c1 * z1);
			}
	}
	for (int n1 = 0; n1 < 168; n1++)
		for (int n2 = 0; n2 < 3; n2++)
			for (int sf = 0; sf < 2; sf++)
				for (int k = 0; k < 62; k++) sss_ft[n2][sf][k][n1] = sss_tab[n1][n2][sf][k];
	/* 36.212 5.1.4.2 rate matching for convolutional codes, D = 40 */
	static const int perm[32] = { 1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
		0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30 };
	short w[192];
	for (int st_ = 0; st_ < 3; st_++)
		for (int k = 0; k < 64; k++) {
			int j = perm[k / 2] + 32 * (k % 2);
			w[st_ * 64 + k] = (short)(j < 24 ? -1 : st_ * 40 + (j - 24));
		}
	for (int k = 0, j = 0; k < 1920; j++)
		if (w[j % 192] >= 0) rm_map[k++] = w[j % 192];
	tables_done = 1;
}

/* ---------------------------------------------------------------- convolutional decoding */
static int parity7(int v) { v &= 0x7f; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return v & 1; }

/* soft[stream*40 + k] > 0 means bit 0. Tail-biting Viterbi by running three wraps. */
static void viterbi_tb(const float *soft, unsigned char *out)
{
	static const int g[3] = { 0133, 0171, 0165 };
	enum { K = 40, STEPS = 3 * K };
	float pm[64], nm[64];
	unsigned char dec[STEPS][64];
	for (int s = 0; s < 64; s++) pm[s] = 0;
	for (int t = 0; t < STEPS; t++) {
		int k = t % K;
		float l0 = soft[k], l1 = soft[40 + k], l2 = soft[80 + k];
		for (int ns = 0; ns < 64; ns++) {
			int u = ns >> 5;
			float best = -1e30f; int bb = 0;
			for (int b = 0; b < 2; b++) {
				int s = ((ns & 31) << 1) | b, reg = (u << 6) | s;
				float m = pm[s] + (parity7(reg & g[0]) ? -l0 : l0) + (parity7(reg & g[1]) ? -l1 : l1)
					+ (parity7(reg & g[2]) ? -l2 : l2);
				if (m > best) { best = m; bb = b; }
			}
			nm[ns] = best; dec[t][ns] = (unsigned char)bb;
		}
		float mx = nm[0];
		for (int s = 1; s < 64; s++) if (nm[s] > mx) mx = nm[s];
		for (int s = 0; s < 64; s++) pm[s] = nm[s] - mx;
	}
	int st = 0;
	for (int s = 1; s < 64; s++) if (pm[s] > pm[st]) st = s;
	for (int t = STEPS - 1; t >= 0; t--) {
		if (t >= K && t < 2 * K) out[t - K] = (unsigned char)(st >> 5);
		st = ((st & 31) << 1) | dec[t][st];
	}
}

static unsigned crc16_bits(const unsigned char *b, int n)
{
	unsigned r = 0;
	for (int i = 0; i < n; i++) {
		unsigned fb = ((r >> 15) & 1) ^ b[i];
		r = (r << 1) & 0xffff;
		if (fb) r ^= 0x1021;
	}
	return r;
}

/* ---------------------------------------------------------------- per-cell state */
typedef struct {
	int used;
	int off_idx;
	lte_cell c;
	int64_t fstart;                 /* absolute sample index of a subframe-0 start */
	int nfr;                        /* stored PBCH frames */
	int64_t fr_pos[MAXFR];
	float fr_soft[MAXFR][3][480];   /* per ports hypothesis (1,2,4), not descrambled */
	double t_emit;
	double rsrp_emitted;
	int sfn_emitted;
	int mt_have, mt_key, mt_sfn;    /* last MIB decode, for the two-in-a-row consistency rule */
	int64_t mt_pos;
} cellst;

struct lte {
	double tuned;
	int offsets[8], noff;
	int duty, blkcount;
	cf *buf; int nbuf;
	int64_t abs_pos;                /* absolute index of buf[0] */
	cellst cells[LTE_MAX_CELLS];
	/* scratch */
	cf *mix; cf *dec;
	struct blockres_ *res;          /* 8 + LTE_MAX_CELLS entries */
};

/* ---------------------------------------------------------------- block analysis */
typedef struct {
	const cf *x; int n;
	float cfo;                      /* Hz */
	int ext;
} sigv;

/* FFT of the 128 samples at 'start' (CFO removed). The window starts 'bo' samples inside the
   cyclic prefix; that circular shift is undone exactly so the grid is aligned to the useful part
   (otherwise a 2*pi*bo/128 per-subcarrier ramp spoils the pilot interpolation). */
static void sym_fft(const sigv *s, int start, int bo, cf *Y)
{
	double w = -2 * M_PI * s->cfo / FS, ph = w * start;
	cf rot = (cf)(cos(ph) + I * sin(ph)), step = (cf)(cos(w) + I * sin(w));
	for (int i = 0; i < NFFT; i++) {
		int t = start + i;
		cf v = (t >= 0 && t < s->n) ? s->x[t] : 0;
		Y[i] = v * rot;
		rot *= step;
	}
	fft(Y, NFFT, 0);
	if (bo) {
		double a = 2 * M_PI * bo / NFFT;
		cf r = 1, st = (cf)(cos(a) + I * sin(a));
		for (int k = 0; k < NFFT; k++) { Y[k] *= r; r *= st; }
	}
}

static int us_off(int ext, int l) { return ext ? 32 + 160 * l : 10 + 137 * l; }  /* useful part start in slot */
#define BO(ext) ((ext) ? 8 : 4)

static void crs_pilots(int pci, int ns, int l, int ext, cf *r12)
{
	unsigned char c[2 * 116];
	uint32_t ci = (uint32_t)(1024u * (7u * (ns + 1) + l + 1) * (2u * pci + 1) + 2u * pci + (ext ? 0 : 1));
	gold(ci, c, 2 * 116);
	for (int j = 0; j < NCRS; j++) {
		int m = 104 + j;
		r12[j] = (cf)(((1 - 2 * c[2 * m]) + I * (1 - 2 * c[2 * m + 1])) * (float)M_SQRT1_2);
	}
}

static int crs_v(int port, int l, int ns)
{
	switch (port) {
	case 0: return l == 0 ? 0 : 3;
	case 1: return l == 0 ? 3 : 0;
	case 2: return 3 * (ns & 1);
	default: return 3 + 3 * (ns & 1);
	}
}

/* raw LS estimates at 12 pilots and freq-interpolated 72-point channel */
static void est_sym(const cf *Y, int pci, int port, int ns, int l, int ext, cf *H72, double *ppow)
{
	cf r[NCRS], h[NCRS];
	crs_pilots(pci, ns, l, ext, r);
	int o = (crs_v(port, l, ns) + pci % 6) % 6;
	double p = 0;
	for (int j = 0; j < NCRS; j++) {
		cf y = Y[re_bin(6 * j + o)];
		h[j] = y * conjf(r[j]);
		p += crealf(y * conjf(y));
	}
	if (ppow) *ppow = p / NCRS;
	/* mild smoothing across pilots */
	cf hs[NCRS];
	for (int j = 0; j < NCRS; j++) {
		int a = j > 0 ? j - 1 : j, b = j < NCRS - 1 ? j + 1 : j;
		hs[j] = 0.25f * h[a] + 0.5f * h[j] + 0.25f * h[b];
		if (j == 0 || j == NCRS - 1) hs[j] = (2.0f * h[j] + h[j == 0 ? 1 : NCRS - 2]) / 3.0f;
	}
	for (int k = 0; k < 72; k++) {
		double pos = (double)(k - o) / 6.0;
		int j = (int)floor(pos);
		if (j < 0) j = 0;
		if (j > NCRS - 2) j = NCRS - 2;
		float f = (float)(pos - j);
		H72[k] = hs[j] + (hs[j + 1] - hs[j]) * f;
	}
}

static void sfbc(cf r0, cf r1, cf h0, cf h1, cf *x0, cf *x1)
{
	*x0 = conjf(h0) * r0 + h1 * conjf(r1);
	*x1 = -h1 * conjf(r0) + conjf(h0) * r1;
}

/* Extract PBCH soft bits of one frame (subframe 0 at F) for ports hypotheses 1,2,4.
   Also measures CRS levels. Returns 0 if out of range. */
typedef struct { double rsrp, rssi, sig, noise; } meas;

/* Channel on the 4 PBCH symbols (slot 1, l = 0..3) for ports 0..3. */
static void chan_pbch(cf Y[2][7][NFFT], int pci, int ext, cf H[4][4][72], double *prs_out)
{
	int nsym = ext ? 6 : 7;
	int lp = nsym - 3;
	double prs = 0, pp;
	/* ports 0/1: LS line fit through t = lp, nsym, nsym+lp */
	for (int port = 0; port < 2; port++) {
		cf a[72], b[72], c[72];
		est_sym(Y[0][lp], pci, port, 0, lp, ext, a, &pp); if (!port) prs += pp;
		est_sym(Y[1][0], pci, port, 1, 0, ext, b, &pp); if (!port) prs += pp;
		est_sym(Y[1][lp], pci, port, 1, lp, ext, c, &pp); if (!port) prs += pp;
		double t0 = lp, t1 = nsym, t2 = nsym + lp, tm = (t0 + t1 + t2) / 3;
		double den = (t0 - tm) * (t0 - tm) + (t1 - tm) * (t1 - tm) + (t2 - tm) * (t2 - tm);
		for (int k = 0; k < 72; k++) {
			cf mean = (a[k] + b[k] + c[k]) / 3.0f;
			cf slope = (cf)(((t0 - tm) * a[k] + (t1 - tm) * b[k] + (t2 - tm) * c[k]) / den);
			for (int l = 0; l < 4; l++) H[port][l][k] = mean + slope * (float)(nsym + l - tm);
		}
	}
	for (int port = 2; port < 4; port++) {
		cf a[72], b[72];
		est_sym(Y[0][1], pci, port, 0, 1, ext, a, NULL);
		est_sym(Y[1][1], pci, port, 1, 1, ext, b, NULL);
		for (int k = 0; k < 72; k++)
			for (int l = 0; l < 4; l++) H[port][l][k] = a[k] + (b[k] - a[k]) * (float)(nsym + l - 1) / nsym;
	}
	if (prs_out) *prs_out = prs;
}

/* PBCH resource elements (36.211 6.6.4: k first, then l), as (l, k) pairs; returns the count */
static int pbch_res(int pci, int ext, unsigned char *rl, unsigned char *rk)
{
	int n = 0, vs3 = pci % 3;
	for (int l = 0; l < 4; l++) {
		int crs_here = (l == 0 || l == 1 || (ext && l == 3));
		for (int k = 0; k < 72; k++) {
			if (crs_here && k % 3 == vs3) continue;
			rl[n] = (unsigned char)l; rk[n] = (unsigned char)k; n++;
		}
	}
	return n;
}

/* A cell whose MIB is known: its PBCH and CRS can be rebuilt and removed so that a weaker
   cell with the same frame timing (typically another sector of the same site) can be decoded. */
typedef struct { int pci, ext, ports, sfn; int64_t pos; unsigned char mib[24]; } interf;

static void conv_enc(const unsigned char *a, int K, unsigned char *d)
{
	static const int g[3] = { 0133, 0171, 0165 };
	int st = 0;
	for (int i = 0; i < 6; i++) st |= a[K - 1 - i] << (5 - i);
	for (int k = 0; k < K; k++) {
		int reg = (a[k] << 6) | st;
		for (int i = 0; i < 3; i++) d[i * K + k] = (unsigned char)parity7(reg & g[i]);
		st = (a[k] << 5) | (st >> 1);
	}
}

static unsigned crc16_bits(const unsigned char *b, int n);

static void cancel_cell(cf Y[2][7][NFFT], int ext, const interf *it, int64_t F)
{
	int nsym = ext ? 6 : 7, lp = nsym - 3;
	int sfn = (int)(((it->sfn + llround((double)(F - it->pos) / FRAME)) % 1024 + 1024) % 1024);
	cf H[4][4][72];
	chan_pbch(Y, it->pci, ext, H, NULL);
	/* rebuild the transport block for this frame's SFN */
	unsigned char a[40], d[120], sc[1920];
	memcpy(a, it->mib, 24);
	for (int i = 0; i < 8; i++) a[6 + i] = (unsigned char)(((sfn >> 2) >> (7 - i)) & 1);
	unsigned crc = crc16_bits(a, 24) ^ (it->ports == 1 ? 0 : it->ports == 2 ? 0xffff : 0x5555);
	for (int i = 0; i < 16; i++) a[24 + i] = (unsigned char)((crc >> (15 - i)) & 1);
	conv_enc(a, 40, d);
	int ebits = ext ? 432 : 480, seg = sfn & 3;
	gold((uint32_t)it->pci, sc, 4 * ebits);
	unsigned char rl[240], rk[240];
	int n = pbch_res(it->pci, ext, rl, rk);
	cf q[240], y[4][240], g[240];
	for (int i = 0; i < n; i++) {
		int e0 = seg * ebits + 2 * i, e1 = e0 + 1;
		int b0 = d[rm_map[e0]] ^ sc[e0], b1 = d[rm_map[e1]] ^ sc[e1];
		q[i] = (cf)(((1 - 2 * b0) + I * (1 - 2 * b1)) * (float)M_SQRT1_2);
	}
	memset(y, 0, sizeof y);
	const float r2 = (float)M_SQRT1_2;
	if (it->ports == 1) for (int i = 0; i < n; i++) y[0][i] = q[i];
	else if (it->ports == 2)
		for (int i = 0; i + 1 < n; i += 2) {
			y[0][i] = q[i] * r2; y[1][i] = -conjf(q[i + 1]) * r2;
			y[0][i + 1] = q[i + 1] * r2; y[1][i + 1] = conjf(q[i]) * r2;
		}
	else
		for (int i = 0; i + 3 < n; i += 4) {
			y[0][i] = q[i] * r2; y[2][i] = -conjf(q[i + 1]) * r2;
			y[0][i + 1] = q[i + 1] * r2; y[2][i + 1] = conjf(q[i]) * r2;
			y[1][i + 2] = q[i + 2] * r2; y[3][i + 2] = -conjf(q[i + 3]) * r2;
			y[1][i + 3] = q[i + 3] * r2; y[3][i + 3] = conjf(q[i + 2]) * r2;
		}
	cf num = 0; double den = 0;
	for (int i = 0; i < n; i++) {
		g[i] = 0;
		for (int p = 0; p < it->ports; p++) g[i] += H[p][rl[i]][rk[i]] * y[p][i];
		num += conjf(g[i]) * Y[1][rl[i]][re_bin(rk[i])];
		den += crealf(g[i] * conjf(g[i]));
	}
	cf alpha = den > 0 ? num / (float)den : 0;
	/* CRS of the known cell in every symbol the PBCH decoder looks at */
	static const int sy[6][2] = { { 0, 0 }, { 0, 1 }, { 0, -1 }, { 1, 0 }, { 1, 1 }, { 1, -1 } };
	cf Hc[6][4][72];
	for (int j = 0; j < 6; j++) {
		int ns = sy[j][0], l = sy[j][1] < 0 ? lp : sy[j][1];
		for (int p = 0; p < it->ports; p++) {
			if ((l == 1) != (p >= 2)) continue;
			est_sym(Y[ns][l], it->pci, p, ns, l, ext, Hc[j][p], NULL);
		}
	}
	for (int i = 0; i < n; i++) Y[1][rl[i]][re_bin(rk[i])] -= alpha * g[i];
	for (int j = 0; j < 6; j++) {
		int ns = sy[j][0], l = sy[j][1] < 0 ? lp : sy[j][1];
		for (int p = 0; p < it->ports; p++) {
			if ((l == 1) != (p >= 2)) continue;
			cf r[NCRS];
			crs_pilots(it->pci, ns, l, ext, r);
			int o = (crs_v(p, l, ns) + it->pci % 6) % 6;
			for (int jj = 0; jj < NCRS; jj++) Y[ns][l][re_bin(6 * jj + o)] -= Hc[j][p][6 * jj + o] * r[jj];
		}
	}
}

static int pbch_frame(const sigv *s, int pci, int64_t F, float soft[3][480], meas *mm, const interf *it, int nit)
{
	int ext = s->ext, nsym = ext ? 6 : 7, bo = BO(ext);
	if (F + us_off(ext, 0) - bo < 0 || F + SLOT + us_off(ext, nsym - 1) + NFFT > s->n) return 0;
	cf Y[2][7][NFFT];
	for (int ns = 0; ns < 2; ns++)
		for (int l = 0; l < nsym; l++)
			sym_fft(s, (int)F + ns * SLOT + us_off(ext, l) - bo, bo, Y[ns][l]);
	int lp = nsym - 3;
	cf H[4][4][72];   /* [port][pbch symbol][k] */
	double prs = 0;
	for (int i = 0; i < nit; i++) cancel_cell(Y, ext, &it[i], F);
	chan_pbch(Y, pci, ext, H, &prs);
	/* measurements: RSRP from port 0 pilots, RSSI over the 72 REs of CRS symbols,
	   SINR from the two slot-start symbols (same pilot positions) */
	if (mm) {
		double rssi = 0;
		int syms[4][2] = { { 0, 0 }, { 0, lp }, { 1, 0 }, { 1, lp } };
		for (int i = 0; i < 4; i++)
			for (int k = 0; k < 72; k++) { cf y = Y[syms[i][0]][syms[i][1]][re_bin(k)]; rssi += crealf(y * conjf(y)); }
		cf ra[NCRS], rb[NCRS];
		crs_pilots(pci, 0, 0, ext, ra); crs_pilots(pci, 1, 0, ext, rb);
		int o = pci % 6;
		double sg = 0, nz = 0;
		for (int j = 0; j < NCRS; j++) {
			cf h1 = Y[0][0][re_bin(6 * j + o)] * conjf(ra[j]), h2 = Y[1][0][re_bin(6 * j + o)] * conjf(rb[j]);
			cf d = h1 - h2, m = 0.5f * (h1 + h2);
			nz += crealf(d * conjf(d)) / 2; sg += crealf(m * conjf(m));
		}
		mm->rsrp = prs / 3 / ((double)NFFT * NFFT);
		mm->rssi = rssi / 4 / ((double)NFFT * NFFT);
		mm->sig = sg; mm->noise = nz;
	}
	/* RE extraction in 36.211 6.6.4 order: k first, then l */
	cf re[240], hh[4][240];
	int n = 0, vs3 = pci % 3;
	for (int l = 0; l < 4; l++) {
		int crs_here = (l == 0 || l == 1 || (ext && l == 3));
		for (int k = 0; k < 72; k++) {
			if (crs_here && k % 3 == vs3) continue;
			if (n >= 240) break;
			re[n] = Y[1][l][re_bin(k)];
			for (int p = 0; p < 4; p++) hh[p][n] = H[p][l][k];
			n++;
		}
	}
	int nbits = 2 * n;
	cf d[240];
	/* 1 port */
	for (int i = 0; i < n; i++) d[i] = conjf(hh[0][i]) * re[i];
	for (int i = 0; i < n; i++) { soft[0][2 * i] = crealf(d[i]); soft[0][2 * i + 1] = cimagf(d[i]); }
	/* 2 ports SFBC */
	for (int i = 0; i + 1 < n; i += 2) {
		cf h0 = 0.5f * (hh[0][i] + hh[0][i + 1]), h1 = 0.5f * (hh[1][i] + hh[1][i + 1]);
		sfbc(re[i], re[i + 1], h0, h1, &d[i], &d[i + 1]);
	}
	for (int i = 0; i < n; i++) { soft[1][2 * i] = crealf(d[i]); soft[1][2 * i + 1] = cimagf(d[i]); }
	/* 4 ports SFBC + FSTD */
	for (int i = 0; i + 3 < n; i += 4) {
		cf h0 = 0.5f * (hh[0][i] + hh[0][i + 1]), h2 = 0.5f * (hh[2][i] + hh[2][i + 1]);
		cf h1 = 0.5f * (hh[1][i + 2] + hh[1][i + 3]), h3 = 0.5f * (hh[3][i + 2] + hh[3][i + 3]);
		sfbc(re[i], re[i + 1], h0, h2, &d[i], &d[i + 1]);
		sfbc(re[i + 2], re[i + 3], h1, h3, &d[i + 2], &d[i + 3]);
	}
	for (int i = 0; i < n; i++) { soft[2][2 * i] = crealf(d[i]); soft[2][2 * i + 1] = cimagf(d[i]); }
	/* normalise each hypothesis to unit mean magnitude */
	for (int h = 0; h < 3; h++) {
		double a = 0;
		for (int i = 0; i < nbits; i++) a += fabsf(soft[h][i]);
		a = a > 0 ? nbits / a : 1;
		for (int i = 0; i < nbits; i++) soft[h][i] *= (float)a;
		for (int i = nbits; i < 480; i++) soft[h][i] = 0;
	}
	return nbits;
}

/* Try to decode a MIB from frames (soft[f], segment of frame f = (seg0 + rel[f]) & 3).
   Returns 1 and fills mib bits/ports/segment-of-last-frame on CRC success. */
static int pbch_try(int pci, int ext, int nf, float (*const *soft)[480], const int *rel,
	unsigned char *mib, int *ports, int *seg_first)
{
	int ebits = ext ? 432 : 480, M = 4 * ebits;
	unsigned char sc[1920];
	gold((uint32_t)pci, sc, M);
	static const int pn[3] = { 1, 2, 4 };
	static const unsigned mask[3] = { 0x0000, 0xffff, 0x5555 };
	const short *map = rm_map;   /* E = 1728 (extended CP) is a prefix of the same circular read-out */
	for (int h = 0; h < 3; h++)
		for (int s0 = 0; s0 < 4; s0++) {
			float acc[120] = { 0 };
			int tti_last = (s0 + rel[nf - 1]) >> 2;
			for (int f = 0; f < nf; f++) {
				int seg = (s0 + rel[f]) & 3;
				if ((s0 + rel[f]) >> 2 != tti_last) continue;   /* other 40 ms TTI: other SFN, other codeword */
				const float *sb = soft[f][h];
				for (int j = 0; j < ebits; j++) {
					int e = seg * ebits + j;
					acc[map[e]] += sc[e] ? -sb[j] : sb[j];
				}
			}
			unsigned char bits[40];
			viterbi_tb(acc, bits);
			unsigned crc = crc16_bits(bits, 24), rx = 0;
			for (int i = 0; i < 16; i++) rx = (rx << 1) | bits[24 + i];
			if ((crc ^ rx) == mask[h]) {
				memcpy(mib, bits, 24);
				*ports = pn[h];
				*seg_first = s0;
				return 1;
			}
		}
	return 0;
}

typedef struct {
	int nid2, pci, ext, tdd;
	double pss_db, cfo, coh, z;
	int tpss, hyp, par, nid1;        /* PSS useful start in block, SSS hypothesis, parity */
	int64_t F;                       /* first subframe-0 start in block (may be negative) */
} cand;

static double cp_cfo(const cf *x, int n, int64_t F, int ext, double coarse)
{
	/* residual CFO from cyclic prefix correlation, at the cell's symbol timing */
	cf acc = 0;
	int cp = ext ? 32 : 9;
	for (int64_t slot = F; slot + SLOT <= n; slot += SLOT) {
		if (slot < 0) continue;
		for (int l = 0; l < (ext ? 6 : 7); l++) {
			int u = (int)slot + us_off(ext, l);
			for (int i = 2; i <= cp - 1; i++) {
				int a = u - i;
				if (a < 0 || a + NFFT >= n) continue;
				acc += x[a] * conjf(x[a + NFFT]);
			}
		}
	}
	double res = -cargf(acc) * FS / (2 * M_PI * NFFT);
	/* the CP estimate is unambiguous over +-7.5 kHz around 0; snap the coarse estimate */
	double best = res, bd = 1e9;
	for (int k = -2; k <= 2; k++) {
		double c = res + k * 15000.0;
		if (fabs(c - coarse) < bd) { bd = fabs(c - coarse); best = c; }
	}
	return best;
}

static int find_cells(const cf *x, int n, cf *dec, cand *out, int maxc)
{
	/* decimate by 2 (half-band filter: odd taps around the centre are zero and skipped),
	   into split real/imag arrays so that the correlation below vectorises */
	int nd = (n - DEC_TAPS) / 2;
	int stride = nd + 64;
	float *xr = (float *)dec, *xi = xr + stride, *cr = xi + stride, *ci = cr + stride;
	for (int m = 0; m < stride; m++) xr[m] = xi[m] = 0;
	const float *xf = (const float *)x;           /* interleaved re, im */
	for (int i = 0; i < DEC_TAPS; i++) {
		float hh = dec_h[i];
		if (hh == 0) continue;
		const float *q = xf + 2 * i;
		for (int m = 0; m < nd; m++) { xr[m] += hh * q[4 * m]; xi[m] += hh * q[4 * m + 1]; }
	}
	int nh = NHALF;
	while (nh > 1 && (nh - 1) * (HALF / 2) + HALF / 2 + 64 > nd) nh--;
	int nt = (nh - 1) * (HALF / 2) + HALF / 2;    /* lags needed */
	float met[3][HALF / 2];
	double tot = 0;
	for (int r = 0; r < 3; r++) {
		const float *pr = pss64_re[r], *pi = pss64_im[r];
		for (int t = 0; t < nt; t++) cr[t] = ci[t] = 0;
		for (int i = 0; i < 64; i++) {               /* x * conj(replica), all lags at once */
			float a = pr[i], b = pi[i];
			const float *u = xr + i, *v = xi + i;
			for (int t = 0; t < nt; t++) { cr[t] += u[t] * a + v[t] * b; ci[t] += v[t] * a - u[t] * b; }
		}
		for (int p = 0; p < HALF / 2; p++) {
			float m = 0;
			for (int h = 0; h < nh; h++) { int t = p + h * (HALF / 2); m += cr[t] * cr[t] + ci[t] * ci[t]; }
			met[r][p] = m; tot += m;
		}
	}
	double floor_ = tot / (3.0 * HALF / 2);
	/* candidate peaks */
	int nc = 0;
	for (int r = 0; r < 3; r++) {
		double first = 0;
		for (int iter = 0; iter < 4 && nc < maxc; iter++) {
			int bp = 0;
			for (int p = 1; p < HALF / 2; p++) if (met[r][p] > met[r][bp]) bp = p;
			double ratio = met[r][bp] / floor_;
			if (ratio < 6.0) break;      /* ~7.8 dB over the floor */
			if (iter == 0) first = ratio;
			else if (ratio < 8.0 || ratio < first / 30.0) break;   /* further peaks: >9 dB and within 15 dB */
			/* fine timing at full rate */
			int tc = 2 * bp + (DEC_TAPS - 1) / 2, bt = tc;
			double bm = -1;
			for (int t = tc - 4; t <= tc + 4; t++) {
				double m = 0;
				for (int h = 0; h < nh; h++) {
					int t0 = t + h * HALF;
					if (t0 < 0 || t0 + NFFT > n) continue;
					cf a = 0;
					for (int i = 0; i < NFFT; i++) a += x[t0 + i] * conjf(pss_t128[r][i]);
					m += crealf(a * conjf(a));
				}
				if (m > bm) { bm = m; bt = t; }
			}
			/* coarse CFO from the two PSS halves */
			cf cc = 0;
			for (int h = 0; h < nh; h++) {
				int t0 = bt + h * HALF;
				if (t0 < 0 || t0 + NFFT > n) continue;
				cf a = 0, b = 0;
				for (int i = 0; i < 64; i++) a += x[t0 + i] * conjf(pss_t128[r][i]);
				for (int i = 64; i < NFFT; i++) b += x[t0 + i] * conjf(pss_t128[r][i]);
				cc += b * conjf(a);
			}
			cand *c = &out[nc++];
			memset(c, 0, sizeof *c);
			c->nid2 = r;
			c->pss_db = 10 * log10(ratio);
			c->cfo = cargf(cc) * FS / (2 * M_PI * 64);
			c->F = bt;    /* temporarily: PSS useful start */
			for (int p = bp - 24; p <= bp + 24; p++) met[r][(p + HALF / 2) % (HALF / 2)] = 0;
		}
	}
	return nc;
}

/* SSS detection for a PSS candidate; sets pci/ext/tdd/F. Returns 0 if unreliable. */
static int detect_sss(const cf *x, int n, cand *c, const cand *known, int nk)
{
	static const struct { int ext, tdd, off; } hyp[4] = {
		{ 0, 0, 137 }, { 1, 0, 160 }, { 0, 1, 412 }, { 1, 1, 480 } };
	int tp = (int)c->F;
	double best = -1e30;
	int bh = 0, bn1 = 0, bpar = 0;
	sigv s = { x, n, (float)c->cfo, 0 };
	double cor_all[4][168][2], corm[4][168][2];
	double mag[4] = { 0 };
	memset(cor_all, 0, sizeof cor_all);
	memset(corm, 0, sizeof corm);
	for (int hi = 0; hi < 4; hi++) {
		int bo = BO(hyp[hi].ext);
		double (*cor)[2] = cor_all[hi];
		int used = 0;
		float za[2][62], zma[2][62];       /* real parts summed per half-frame parity */
		memset(za, 0, sizeof za); memset(zma, 0, sizeof zma);
		for (int h = 0; h < NHALF; h++) {
			int t0 = tp + h * HALF;
			if (t0 - hyp[hi].off - bo < 0 || t0 + NFFT > n) continue;
			cf Yp[NFFT], Ys[NFFT], hp[62], hs[62], z[62], zm[62];
			sym_fft(&s, t0 - bo, bo, Yp);
			sym_fft(&s, t0 - hyp[hi].off - bo, bo, Ys);
			cf yp[62], ys[62];
			for (int k = 0; k < 62; k++) { yp[k] = Yp[re_bin(k + 5)]; ys[k] = Ys[re_bin(k + 5)]; }
			/* successive cancellation: remove the PSS/SSS of cells already found at this timing */
			for (int q = 0; q < nk; q++) {
				const cand *kc = &known[q];
				if (abs(kc->tpss - tp) > 3 || kc->hyp != hi || kc->nid2 == c->nid2) continue;
				cf hk[62], hm[62];
				for (int k = 0; k < 62; k++) hk[k] = yp[k] * conjf(pss_f[kc->nid2][k]);
				for (int k = 0; k < 62; k++) {
					cf a = 0; int cnt = 0;
					for (int d = -2; d <= 2; d++) { int j = k + d; if (j >= 0 && j < 62) { a += hk[j]; cnt++; } }
					hm[k] = a / (float)cnt;
				}
				const signed char *sq = sss_tab[kc->nid1][kc->nid2][kc->par ^ (h & 1)];
				for (int k = 0; k < 62; k++) { yp[k] -= hm[k] * pss_f[kc->nid2][k]; ys[k] -= hm[k] * (float)sq[k]; }
			}
			for (int k = 0; k < 62; k++) hp[k] = yp[k] * conjf(pss_f[c->nid2][k]);
			for (int k = 0; k < 62; k++) {
				cf a = 0;
				for (int d = -2; d <= 2; d++) { int j = k + d; if (j >= 0 && j < 62) a += hp[j]; }
				hs[k] = a;
			}
			/* phase-only equalisation: a few strong narrowband spurs (GSM carriers next door)
			   must not dominate the coherence measure */
			for (int k = 0; k < 62; k++) {
				cf v = ys[k] * conjf(hs[k]);
				float a = cabsf(v);
				z[k] = a > 0 ? v / a : 0;
				zm[k] = v;
				mag[hi] += 1;
			}
			int par = h & 1;
			for (int k = 0; k < 62; k++) { za[par][k] += crealf(z[k]); zma[par][k] += crealf(zm[k]); }
			used++;
		}
		if (!used) continue;
		/* correlation is linear: half-frames of equal parity share the SSS sequence, so correlate
		   the two parity sums against all 168 x 2 sequences, vectorised over the cell id */
		for (int sf = 0; sf < 2; sf++) {
			float acc[168] = { 0 }, accm[168] = { 0 };
			for (int k = 0; k < 62; k++) {
				const float *t0 = sss_ft[c->nid2][sf][k], *t1 = sss_ft[c->nid2][sf ^ 1][k];
				float w0 = za[0][k], w1 = za[1][k], m0 = zma[0][k], m1 = zma[1][k];
				for (int n1 = 0; n1 < 168; n1++) {
					acc[n1] += t0[n1] * w0 + t1[n1] * w1;
					accm[n1] += t0[n1] * m0 + t1[n1] * m1;
				}
			}
			for (int n1 = 0; n1 < 168; n1++) { cor[n1][sf] = acc[n1]; corm[hi][n1][sf] = accm[n1]; }
		}
		for (int n1 = 0; n1 < 168; n1++)
			for (int sf = 0; sf < 2; sf++) {
				double v = cor[n1][sf];
				if (v > best) { best = v; bh = hi; bn1 = n1; bpar = sf; }
			}
	}
	if (best <= 0) return 0;
	c->ext = hyp[bh].ext; c->tdd = hyp[bh].tdd;
	c->tpss = tp; c->hyp = bh; c->par = bpar; c->nid1 = bn1;
	c->pci = 3 * bn1 + c->nid2;
	c->coh = mag[bh] > 0 ? best / mag[bh] : 0;
	/* z-score of the amplitude-weighted correlation of the chosen hypothesis against all
	   hypotheses of the same CP/duplex assumption (scale free, robust at low SNR) */
	{
		double m1 = 0, m2 = 0; int cnt = 0;
		for (int n1 = 0; n1 < 168; n1++)
			for (int sf = 0; sf < 2; sf++) { double v = corm[bh][n1][sf]; m1 += v; m2 += v * v; cnt++; }
		m1 /= cnt; m2 = m2 / cnt - m1 * m1;
		c->z = m2 > 0 ? (corm[bh][bn1][bpar] - m1) / sqrt(m2) : 0;
	}
	if (lte_dbg) fprintf(stderr, "cand nid2=%d pss=%.1f pci=%d hyp=%d coh=%.2f z=%.1f\n", c->nid2, c->pss_db, c->pci, bh, c->coh, c->z);
	/* frame timing: bpar = subframe (0/5) of the first PSS occurrence */
	int64_t f0;
	if (!c->tdd) f0 = tp - 832;
	else f0 = tp - SLOT * 2 - (c->ext ? 352 : 284);
	if (bpar) f0 -= HALF;
	while (f0 < -FRAME + 2 * SLOT) f0 += FRAME;
	c->F = f0;
	return 1;
}

/* ---------------------------------------------------------------- public helpers */
static const struct { int band; double flow; int noff, nlast; } bands[] = {
	{ 1, 2110e6, 0, 599 }, { 3, 1805e6, 1200, 1949 }, { 7, 2620e6, 2750, 3449 },
	{ 8, 925e6, 3450, 3799 }, { 20, 791e6, 6150, 6449 }, { 28, 758e6, 9210, 9659 },
	{ 31, 462.5e6, 9870, 9919 }, { 32, 1452e6, 9920, 10359 }, { 38, 2570e6, 37750, 38249 },
};

int lte_earfcn(double f, int *band)
{
	/* B20 before B28 (Europe) */
	static const int order[] = { 4, 3, 0, 1, 2, 5, 6, 7, 8 };
	for (unsigned i = 0; i < sizeof order / sizeof *order; i++) {
		int b = order[i];
		int e = bands[b].noff + (int)lround((f - bands[b].flow) / 100e3);
		if (e >= bands[b].noff && e <= bands[b].nlast) { if (band) *band = bands[b].band; return e; }
	}
	if (band) *band = 0;
	return 0;
}

double lte_earfcn_hz(int e)
{
	for (unsigned i = 0; i < sizeof bands / sizeof *bands; i++)
		if (e >= bands[i].noff && e <= bands[i].nlast) return bands[i].flow + (e - bands[i].noff) * 100e3;
	return 0;
}

int lte_scan_plan(int band, uint32_t *tune, int max)
{
	for (unsigned i = 0; i < sizeof bands / sizeof *bands; i++) {
		if (bands[i].band != band) continue;
		double lo = bands[i].flow, hi = lo + (bands[i].nlast - bands[i].noff) * 100e3;
		if (hi > 1766e6) return 0;     /* R828D upper limit (B3 and up do not tune) */
		int n = 0;
		/* the first carrier centre is >= 0.7 MHz above the band edge */
		for (double f = lo + 1.0e6; f <= hi - 0.4e6 && n < max; f += 600e3) tune[n++] = (uint32_t)f;
		return n;
	}
	return 0;
}

/* ---------------------------------------------------------------- analysis of one block, one offset */
typedef struct blockres_ {
	cand c;
	float soft[MAXFR][3][480];
	int64_t fpos[MAXFR];
	int nf;
	meas m; int nm;
	int tracked;                     /* not detected in this block, followed from earlier timing */
} blockres;

static int analyse(const cf *x, int n, cf *dec, blockres *res, int maxr)
{
	cand cs[MAXCAND], known[MAXCAND];
	int nc = find_cells(x, n, dec, cs, MAXCAND), nr = 0, nknown = 0;
	interf dec_ok[8]; int ndec = 0;   /* cells decoded in this block, for PBCH cancellation */
	cand dec_c[8];
	/* strongest PSS first so that cancellation helps the weaker ones */
	for (int i = 0; i < nc; i++)
		for (int j = i + 1; j < nc; j++)
			if (cs[j].pss_db > cs[i].pss_db) { cand t = cs[i]; cs[i] = cs[j]; cs[j] = t; }
	for (int i = 0; i < nc && nr < maxr; i++) {
		cand c = cs[i];
		c.tpss = (int)c.F;
		if (!detect_sss(x, n, &c, known, nknown)) continue;
		if (c.coh < COH_MIN && c.z < Z_MIN) continue;   /* weak ones must prove themselves by MIB CRC */
		if (nknown < MAXCAND) known[nknown++] = c;
		/* merge duplicates (same PCI) */
		int dup = 0;
		for (int j = 0; j < nr; j++) if (res[j].c.pci == c.pci) dup = 1;
		if (dup) continue;
		c.cfo = cp_cfo(x, n, c.F, c.ext, c.cfo);
		blockres *r = &res[nr];
		memset(&r->m, 0, sizeof r->m); r->nm = 0; r->nf = 0;
		r->c = c;
		sigv s = { x, n, (float)c.cfo, c.ext };
		interf sic[8]; int sic_n = 0;
		for (int j = 0; j < ndec; j++) {
			int64_t d = (dec_c[j].F - c.F) % FRAME;
			if (d < 0) d += FRAME;
			if ((d <= 4 || d >= FRAME - 4) && dec_c[j].ext == c.ext && dec_c[j].pci != c.pci) sic[sic_n++] = dec_ok[j];
		}
		for (int64_t F = c.F; F < n && r->nf < MAXFR; F += FRAME) {
			meas m;
			if (pbch_frame(&s, c.pci, F, r->soft[r->nf], &m, sic_n ? sic : NULL, sic_n)) {
				r->fpos[r->nf++] = F;
				r->m.rsrp += m.rsrp; r->m.rssi += m.rssi; r->m.sig += m.sig; r->m.noise += m.noise; r->nm++;
			}
		}
		/* decode here as well so that weaker cells at the same timing can cancel this one */
		for (int f = 0; f < r->nf && ndec < 8; f++) {
			float (*sp[1])[480] = { r->soft[f] };
			int rel[1] = { 0 }, ports, seg;
			unsigned char mib[24];
			if (pbch_try(c.pci, c.ext, 1, sp, rel, mib, &ports, &seg)) {
				interf *it = &dec_ok[ndec];
				it->pci = c.pci; it->ext = c.ext; it->ports = ports; it->pos = r->fpos[f];
				memcpy(it->mib, mib, 24);
				int s8 = 0;
				for (int b = 6; b < 14; b++) s8 = s8 << 1 | mib[b];
				it->sfn = (s8 * 4 + seg) & 1023;
				dec_c[ndec++] = c;
				break;
			}
		}
		nr++;
	}
	return nr;
}

static void fill_mib(lte_cell *c, const unsigned char *b, int ports, int seg)
{
	static const int nrb[8] = { 6, 15, 25, 50, 75, 100, 0, 0 };
	static const double bw[8] = { 1.4, 3, 5, 10, 15, 20, 0, 0 };
	int v = b[0] << 2 | b[1] << 1 | b[2];
	c->n_rb = nrb[v]; c->bw_mhz = bw[v];
	c->phich_ext = b[3];
	c->phich_ng = b[4] << 1 | b[5];
	int s8 = 0;
	for (int i = 6; i < 14; i++) s8 = s8 << 1 | b[i];
	c->sfn = (s8 * 4 + seg) & 1023;
	c->ports = ports;
	c->mib_ok = 1;
}

static void fill_meas(lte_cell *c, const blockres *r)
{
	if (r->nm) {
		double rsrp = r->m.rsrp / r->nm, rssi = r->m.rssi / r->nm;
		c->rsrp_dbfs = 10 * log10(rsrp + 1e-20);
		c->rsrq_db = 10 * log10(6.0 * rsrp / (rssi + 1e-20));
		double nz = r->m.noise / r->nm, sg = r->m.sig / r->nm - nz / 2;
		double v = 10 * log10((sg > 1e-20 ? sg : 1e-20) / (nz + 1e-20));
		c->sinr_db = v < -20 ? -20 : v > 40 ? 40 : v;
	}
}

int lte_analyse(const float *iq, int nsamp, double tuned, int off, lte_cell *out, int max)
{
	init_tables();
	cf *x = malloc(sizeof(cf) * (size_t)nsamp), *dec = malloc(sizeof(cf) * ((size_t)nsamp + 256));
	blockres *res = malloc(sizeof(blockres) * 8);
	double w = -2 * M_PI * off / (double)FS;
	for (int i = 0; i < nsamp; i++) {
		double ph = w * i;
		x[i] = (cf)(iq[2 * i] + I * iq[2 * i + 1]) * (cf)(cos(ph) + I * sin(ph));
	}
	int nout = 0, mt_key[64], mt_sfn[64];
	int64_t mt_pos[64];
	if (max > 64) max = 64;
	for (int i = 0; i < 64; i++) { mt_key[i] = -1; mt_sfn[i] = 0; mt_pos[i] = 0; }
	for (int pos = 0; pos + BLOCK <= nsamp || (pos == 0 && nsamp >= HALF * 3); pos += BLOCK) {
		int n = nsamp - pos < BLOCK ? nsamp - pos : BLOCK;
		int nr = analyse(x + pos, n, dec, res, 8);
		for (int i = 0; i < nr; i++) {
			blockres *r = &res[i];
			int k;
			for (k = 0; k < nout; k++) if (out[k].pci == r->c.pci) break;
			if (k == nout) {
				if (nout >= max) continue;
				memset(&out[k], 0, sizeof out[k]);
				nout++;
			}
			lte_cell *c = &out[k];
			c->pci = r->c.pci; c->nid1 = r->c.pci / 3; c->nid2 = r->c.nid2;
			c->ext_cp = r->c.ext; c->tdd = r->c.tdd;
			c->freq_hz = tuned + off; c->earfcn = lte_earfcn(c->freq_hz, &c->band);
			c->cfo_hz = r->c.cfo; c->pss_db = r->c.pss_db; c->sss_q = r->c.coh;
			c->seen++;
			c->t_last = (pos + n) / (double)FS;
			fill_meas(c, r);
			for (int f = 0; f < r->nf; f++) {
				float (*sp[1])[480] = { r->soft[f] };
				int rel[1] = { 0 }, ports, seg;
				unsigned char mib[24];
				if (pbch_try(c->pci, c->ext_cp, 1, sp, rel, mib, &ports, &seg)) {
					lte_cell t = *c;
					fill_mib(&t, mib, ports, seg);
					int64_t p = pos + r->fpos[f];
					int key = t.n_rb * 100 + t.ports * 10 + t.phich_ext * 4 + t.phich_ng;
					int df = (int)llround((double)(p - mt_pos[k]) / FRAME);
					if (mt_key[k] == key && (((t.sfn - mt_sfn[k] - df) % 1024) + 1024) % 1024 == 0) {
						fill_mib(c, mib, ports, seg); c->mib_count++;
					}
					mt_key[k] = key; mt_sfn[k] = t.sfn; mt_pos[k] = p;
				}
			}
		}
		if (n < BLOCK) break;
	}
	free(x); free(dec); free(res);
	/* keep what the streaming decoder would report */
	int m = 0;
	for (int i = 0; i < nout; i++)
		if (out[i].mib_ok || (out[i].seen >= 2 && out[i].sss_q >= COH_MIN)) out[m++] = out[i];
	return m;
}

/* ---------------------------------------------------------------- streaming */
lte *lte_new(void)
{
	init_tables();
	lte *l = calloc(1, sizeof *l);
	l->buf = malloc(sizeof(cf) * BLOCK);
	l->mix = malloc(sizeof(cf) * BLOCK);
	l->dec = malloc(sizeof(cf) * (BLOCK + 256));   /* 4 float arrays of nd + 64 */
	l->res = malloc(sizeof(blockres) * (8 + LTE_MAX_CELLS));
	l->noff = 1; l->duty = 1;
	return l;
}

void lte_free(lte *l)
{
	if (!l) return;
	free(l->buf); free(l->mix); free(l->dec); free(l->res); free(l);
}

void lte_reset(lte *l, double tuned)
{
	l->tuned = tuned;
	l->nbuf = 0; l->blkcount = 0;
	memset(l->cells, 0, sizeof l->cells);
}

void lte_set_offsets(lte *l, const int *hz, int n)
{
	if (n < 1) { l->offsets[0] = 0; l->noff = 1; return; }
	if (n > 8) n = 8;
	memcpy(l->offsets, hz, sizeof(int) * (size_t)n);
	l->noff = n;
	memset(l->cells, 0, sizeof l->cells);
}

void lte_set_duty(lte *l, int duty) { l->duty = duty < 1 ? 1 : duty; }

static int cell_cmp(const void *a, const void *b)
{
	const lte_cell *x = a, *y = b;
	if (x->mib_ok != y->mib_ok) return y->mib_ok - x->mib_ok;
	return x->rsrp_dbfs < y->rsrp_dbfs ? 1 : x->rsrp_dbfs > y->rsrp_dbfs ? -1 : 0;
}

int lte_cells(lte *l, lte_cell *out, int max)
{
	int n = 0;
	for (int i = 0; i < LTE_MAX_CELLS && n < max; i++) {
		cellst *s = &l->cells[i];
		if (!s->used) continue;
		if (!s->c.mib_ok && (s->c.seen < 2 || s->c.sss_q < COH_MIN)) continue;
		out[n++] = s->c;
	}
	qsort(out, (size_t)n, sizeof *out, cell_cmp);
	return n;
}

/* Follow a known cell into a block where the PSS search missed it: predicted frame timing,
   +-6 sample PSS refinement, CP-based CFO update, PBCH frames for soft combining. */
static int track(const cf *x, int n, const cellst *s, int64_t abs_pos, blockres *r)
{
	const lte_cell *c = &s->c;
	int64_t F = (s->fstart - abs_pos) % FRAME;
	if (F < 0) F += FRAME;
	int off = c->tdd ? 2 * SLOT + (c->ext_cp ? 352 : 284) : 832;
	int bd = 0; double bm = -1;
	for (int d = -6; d <= 6; d++) {
		double m = 0;
		for (int h = 0; h < NHALF; h++) {
			int64_t t0 = F + off + d + (int64_t)h * HALF;
			if (t0 < 0 || t0 + NFFT > n) continue;
			cf a = 0;
			for (int i = 0; i < NFFT; i++) a += x[t0 + i] * conjf(pss_t128[c->nid2][i]);
			m += crealf(a * conjf(a));
		}
		if (m > bm) { bm = m; bd = d; }
	}
	F += bd;
	memset(&r->c, 0, sizeof r->c);
	r->c.nid2 = c->nid2; r->c.nid1 = c->nid1; r->c.pci = c->pci;
	r->c.ext = c->ext_cp; r->c.tdd = c->tdd;
	r->c.pss_db = c->pss_db; r->c.coh = c->sss_q;
	r->c.cfo = cp_cfo(x, n, F, c->ext_cp, c->cfo_hz);
	r->c.F = F;
	r->nf = 0; r->nm = 0; memset(&r->m, 0, sizeof r->m);
	r->tracked = 1;
	sigv sv = { x, n, (float)r->c.cfo, c->ext_cp };
	for (int64_t f = F; f < n && r->nf < MAXFR; f += FRAME) {
		meas m;
		if (pbch_frame(&sv, c->pci, f, r->soft[r->nf], &m, NULL, 0)) {
			r->fpos[r->nf++] = f;
			r->m.rsrp += m.rsrp; r->m.rssi += m.rssi; r->m.sig += m.sig; r->m.noise += m.noise; r->nm++;
		}
	}
	return r->nf > 0;
}

static void run_block(lte *l, lte_emit emit, void *user)
{
	double tnow = (l->abs_pos + BLOCK) / (double)FS;
	for (int oi = 0; oi < l->noff; oi++) {
		const cf *x = l->buf;
		if (l->offsets[oi]) {
			double w = -2 * M_PI * l->offsets[oi] / (double)FS;
			for (int i = 0; i < BLOCK; i++) {
				double ph = w * (double)(l->abs_pos + i);
				l->mix[i] = l->buf[i] * (cf)(cos(ph) + I * sin(ph));
			}
			x = l->mix;
		}
		blockres *res = l->res;
		int nr = analyse(x, BLOCK, l->dec, res, 8);
		for (int i = 0; i < nr; i++) res[i].tracked = 0;
		for (int k = 0; k < LTE_MAX_CELLS; k++) {
			cellst *s = &l->cells[k];
			if (!s->used || s->off_idx != oi || !s->c.mib_ok || tnow - s->c.t_last > 3.0) continue;
			int found = 0;
			for (int i = 0; i < nr; i++) if (res[i].c.pci == s->c.pci) found = 1;
			if (!found && track(x, BLOCK, s, l->abs_pos, &res[nr])) nr++;
		}
		for (int i = 0; i < nr; i++) {
			blockres *r = &res[i];
			cellst *s = NULL;
			for (int k = 0; k < LTE_MAX_CELLS; k++)
				if (l->cells[k].used && l->cells[k].c.pci == r->c.pci && l->cells[k].off_idx == oi) { s = &l->cells[k]; break; }
			if (!s) {   /* new, or replace the stalest */
				int bk = -1; double bt = 1e30;
				for (int k = 0; k < LTE_MAX_CELLS; k++) {
					if (!l->cells[k].used) { bk = k; break; }
					if (l->cells[k].c.t_last < bt) { bt = l->cells[k].c.t_last; bk = k; }
				}
				s = &l->cells[bk];
				memset(s, 0, sizeof *s);
				s->used = 1; s->off_idx = oi; s->t_emit = -1e9; s->sfn_emitted = -1;
			}
			lte_cell *c = &s->c;
			int was_mib = c->mib_ok;
			c->pci = r->c.pci; c->nid1 = r->c.pci / 3; c->nid2 = r->c.nid2;
			c->ext_cp = r->c.ext; c->tdd = r->c.tdd;
			c->freq_hz = l->tuned + l->offsets[oi]; c->earfcn = lte_earfcn(c->freq_hz, &c->band);
			c->cfo_hz = r->c.cfo; c->pss_db = r->c.pss_db; c->sss_q = r->c.coh;
			if (!r->tracked) { c->seen++; c->t_last = tnow; }
			s->fstart = l->abs_pos + r->c.F;
			lte_cell prev = *c;
			fill_meas(c, r);
			if (prev.seen > 1 && prev.rsrp_dbfs != 0) {   /* smooth levels */
				c->rsrp_dbfs = 0.7 * prev.rsrp_dbfs + 0.3 * c->rsrp_dbfs;
				c->rsrq_db = 0.7 * prev.rsrq_db + 0.3 * c->rsrq_db;
				c->sinr_db = 0.7 * prev.sinr_db + 0.3 * c->sinr_db;
			}
			/* store frames (absolute positions) for soft combining across blocks */
			for (int f = 0; f < r->nf; f++) {
				if (s->nfr == MAXFR) {
					memmove(s->fr_pos, s->fr_pos + 1, sizeof(int64_t) * (MAXFR - 1));
					memmove(s->fr_soft, s->fr_soft + 1, sizeof(s->fr_soft[0]) * (MAXFR - 1));
					s->nfr--;
				}
				s->fr_pos[s->nfr] = l->abs_pos + r->fpos[f];
				memcpy(s->fr_soft[s->nfr], r->soft[f], sizeof(s->fr_soft[0]));
				s->nfr++;
			}
			/* drop frames whose timing no longer fits the current frame grid */
			int64_t ref = s->fr_pos[s->nfr - 1];
			int keep = 0;
			for (int f = 0; f < s->nfr; f++) {
				int64_t d = ref - s->fr_pos[f];
				int64_t rr = d % FRAME; if (rr > FRAME / 2) rr -= FRAME;
				if (llabs(rr) <= 8 && d < (int64_t)FRAME * 400) {
					if (keep != f) { s->fr_pos[keep] = s->fr_pos[f]; memcpy(s->fr_soft[keep], s->fr_soft[f], sizeof s->fr_soft[0]); }
					keep++;
				}
			}
			s->nfr = keep;
			/* decode: newest single frames first, then all stored frames combined */
			unsigned char mib[24]; int ports, seg, ok = 0;
			for (int f = s->nfr - 1; f >= 0 && f >= s->nfr - r->nf && !ok; f--) {
				float (*sp[1])[480] = { s->fr_soft[f] };
				int rel[1] = { 0 };
				if (pbch_try(c->pci, c->ext_cp, 1, sp, rel, mib, &ports, &seg)) {
					ok = 1;
					seg = (seg + (int)((s->fr_pos[s->nfr - 1] - s->fr_pos[f] + FRAME / 2) / FRAME)) & 3;
				}
			}
			if (!ok && s->nfr > 1) {
				float (*sp[MAXFR])[480]; int rel[MAXFR];
				for (int f = 0; f < s->nfr; f++) {
					sp[f] = s->fr_soft[f];
					rel[f] = (int)((s->fr_pos[f] - s->fr_pos[0] + FRAME / 2) / FRAME);
				}
				if (pbch_try(c->pci, c->ext_cp, s->nfr, sp, rel, mib, &ports, &seg)) {
					ok = 2;
					seg = (seg + rel[s->nfr - 1]) & 3;
				}
			}
			if (lte_dbg) fprintf(stderr, "blk pci=%d tracked=%d nf=%d nfr=%d ok=%d\n", c->pci, r->tracked, r->nf, s->nfr, ok);
			if (ok) {
				/* a MIB counts only when it agrees with the previous decode (same content,
				   SFN advanced by exactly the elapsed frames): CRC-16 alone is too weak a guard
				   against the many hypotheses tried on weak candidates */
				lte_cell t = *c;
				fill_mib(&t, mib, ports, seg);
				int64_t pos = s->fr_pos[s->nfr - 1];
				int key = t.n_rb * 100 + t.ports * 10 + t.phich_ext * 4 + t.phich_ng, agree = 0;
				if (s->mt_have) {
					int df = (int)llround((double)(pos - s->mt_pos) / FRAME);
					agree = key == s->mt_key && (((t.sfn - s->mt_sfn - df) % 1024) + 1024) % 1024 == 0;
				}
				s->mt_have = 1; s->mt_key = key; s->mt_sfn = t.sfn; s->mt_pos = pos;
				if (agree) { fill_mib(c, mib, ports, seg); c->mib_count++; c->t_last = tnow; }
			}
			/* emit */
			int show = c->mib_ok || (c->seen >= 2 && c->sss_q >= COH_MIN);
			if (emit && show && ((c->mib_ok && !was_mib) || s->t_emit < 0 ||
				(tnow - s->t_emit >= 1.0 && (fabs(c->rsrp_dbfs - s->rsrp_emitted) >= 1.0 || tnow - s->t_emit >= 2.0)))) {
				emit(user, c);
				s->t_emit = tnow; s->rsrp_emitted = c->rsrp_dbfs;
			}
		}
	}
}

void lte_process(lte *l, const unsigned char *iq, int len, lte_emit emit, void *user)
{
	int ns = len / 2;
	for (int i = 0; i < ns; ) {
		int take = BLOCK - l->nbuf;
		if (take > ns - i) take = ns - i;
		int active = (l->blkcount % l->duty) == 0;
		if (active)
			for (int k = 0; k < take; k++) {
				const unsigned char *p = iq + 2 * (i + k);
				l->buf[l->nbuf + k] = (cf)(((float)p[0] - 127.4f) + I * ((float)p[1] - 127.4f)) * (1.0f / 128.0f);
			}
		l->nbuf += take; i += take;
		if (l->nbuf == BLOCK) {
			if (active) run_block(l, emit, user);
			l->abs_pos += BLOCK;
			l->nbuf = 0;
			l->blkcount++;
		}
	}
}
