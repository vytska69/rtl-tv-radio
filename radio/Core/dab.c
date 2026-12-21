/*
 * dab - DAB / DAB+ receiver, transmission mode I. See dab.h. GPL-3.0-or-later
 *
 * Written from ETSI EN 300 401 V2.1.1 (DAB) and ETSI TS 102 563 V2.1.1 (DAB+); no code from
 * other receivers. Clause numbers below refer to EN 300 401 unless marked TS 102 563.
 */
#include "dab.h"
#include "dab_audio.h"
#include "rdstables.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <complex.h>
#include <pthread.h>

typedef float complex cf;

/* mode I parameters (table 22), in samples at 2.048 MS/s */
#define TF 196608
#define TN 2656
#define TS 2552
#define TU 2048
#define TG 504
#define NC 1536
#define NSYM 76                /* PRS + 75 data symbols */
#define WIN_ADV 64             /* FFT window starts this far into the guard before the useful part */
#define BUFN (TF * 3)
#define CIF_BITS 55296         /* 864 CU x 64 bits */
#define FIC_BITS (3 * 2 * NC)

enum { ST_SEARCH = 0, ST_TRACK = 1 };

/* ---------------- static tables ---------------- */

static int tabs_ready;
static pthread_mutex_t tabs_lk = PTHREAD_MUTEX_INITIALIZER;
static cf prs_ref[2048];             /* phase reference symbol z1,k by FFT bin (0 for unused bins) */
static int fmap[NC];                 /* QPSK symbol n -> FFT bin of carrier F(n) */
static int fmap_k[NC];               /* n -> carrier index k */
static uint8_t prbs[43776 + 64];     /* energy dispersal sequence (clause 10.1) */
static uint8_t punct[25][32];        /* puncturing vectors V_PI (table 13) */
static const uint8_t vt[24] = { 1,1,0,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0,0 };
static uint8_t enc_out[64][2];       /* 4 output bits for (state, input) */
static cf twid[1024];
static int bitrev[2048];

/* table 23 rows (k', i, n) for k = -768..-1 then 1..768, 32 carriers per row */
static const short t23[48][3] = {
	{-768,0,1},{-736,1,2},{-704,2,0},{-672,3,1},{-640,0,3},{-608,1,2},{-576,2,2},{-544,3,3},
	{-512,0,2},{-480,1,1},{-448,2,2},{-416,3,3},{-384,0,1},{-352,1,2},{-320,2,3},{-288,3,3},
	{-256,0,2},{-224,1,2},{-192,2,2},{-160,3,1},{-128,0,1},{-96,1,3},{-64,2,1},{-32,3,2},
	{1,0,3},{33,3,1},{65,2,1},{97,1,1},{129,0,2},{161,3,2},{193,2,1},{225,1,0},
	{257,0,2},{289,3,2},{321,2,3},{353,1,3},{385,0,0},{417,3,2},{449,2,1},{481,1,3},
	{513,0,3},{545,3,3},{577,2,3},{609,1,0},{641,0,3},{673,3,0},{705,2,1},{737,1,1}
};
static const uint8_t t24[4][16] = {
	{0,2,0,0,0,0,1,1,2,0,0,0,2,2,1,1},
	{0,3,2,3,0,1,3,0,2,1,2,3,2,3,3,0},
	{0,0,0,2,0,2,1,3,2,2,0,2,2,0,1,3},
	{0,1,2,1,0,3,3,2,2,3,2,1,2,1,3,2}
};

/* table 15: UEP profiles, indexed like table 8 (short form table index 0..63):
   size CU, protection level, bit rate, L1..L4, PI1..PI4 */
typedef struct { short size, level, rate, L[4], PI[4]; } uep_t;
static const uep_t uep[64] = {
	{16,5,32,{3,4,17,0},{5,3,2,0}},   {21,4,32,{3,3,18,0},{11,6,5,0}},  {24,3,32,{3,4,14,3},{15,9,6,8}},
	{29,2,32,{3,4,14,3},{22,13,8,13}},{35,1,32,{3,5,13,3},{24,17,12,17}},
	{24,5,48,{4,3,26,3},{5,4,2,3}},   {29,4,48,{3,4,26,3},{9,6,4,6}},   {35,3,48,{3,4,26,3},{15,10,6,9}},
	{42,2,48,{3,4,26,3},{24,14,8,15}},{52,1,48,{3,5,25,3},{24,18,13,18}},
	{29,5,56,{6,10,23,3},{5,4,2,3}},  {35,4,56,{6,10,23,3},{9,6,4,5}}, {42,3,56,{6,12,21,3},{16,7,6,9}},
	{52,2,56,{6,10,23,3},{23,13,8,13}},
	{32,5,64,{6,9,31,2},{5,3,2,3}},   {42,4,64,{6,9,33,0},{11,6,5,0}}, {48,3,64,{6,12,27,3},{16,8,6,9}},
	{58,2,64,{6,10,29,3},{23,13,8,13}},{70,1,64,{6,11,28,3},{24,18,12,18}},
	{40,5,80,{6,10,41,3},{6,3,2,3}},  {52,4,80,{6,10,41,3},{11,6,5,6}},{58,3,80,{6,11,40,3},{16,8,6,7}},
	{70,2,80,{6,10,41,3},{23,13,8,13}},{84,1,80,{6,10,41,3},{24,17,12,18}},
	{48,5,96,{7,9,53,3},{5,4,2,4}},   {58,4,96,{7,10,52,3},{9,6,4,6}}, {70,3,96,{6,12,51,3},{16,9,6,10}},
	{84,2,96,{6,10,53,3},{22,12,9,12}},{104,1,96,{6,13,50,3},{24,18,13,19}},
	{58,5,112,{14,17,50,3},{5,4,2,5}},{70,4,112,{11,21,49,3},{9,6,4,8}},{84,3,112,{11,23,47,3},{16,8,6,9}},
	{104,2,112,{11,21,49,3},{23,12,9,14}},
	{64,5,128,{12,19,62,3},{5,3,2,4}},{84,4,128,{11,21,61,3},{11,6,5,7}},{96,3,128,{11,22,60,3},{16,9,6,10}},
	{116,2,128,{11,21,61,3},{22,12,9,14}},{140,1,128,{11,20,62,3},{24,17,13,19}},
	{80,5,160,{11,19,87,3},{5,4,2,4}},{104,4,160,{11,23,83,3},{11,6,5,9}},{116,3,160,{11,24,82,3},{16,8,6,11}},
	{140,2,160,{11,21,85,3},{22,11,9,13}},{168,1,160,{11,22,84,3},{24,18,12,19}},
	{96,5,192,{11,20,110,3},{6,4,2,5}},{116,4,192,{11,22,108,3},{10,6,4,9}},{140,3,192,{11,24,106,3},{16,10,6,11}},
	{168,2,192,{11,20,110,3},{22,13,9,13}},{208,1,192,{11,21,109,3},{24,20,13,24}},
	{116,5,224,{12,22,131,3},{8,6,2,6}},{140,4,224,{12,26,127,3},{12,8,4,11}},{168,3,224,{11,20,134,3},{16,10,7,9}},
	{208,2,224,{11,22,132,3},{24,16,10,15}},{232,1,224,{11,24,130,3},{24,20,12,20}},
	{128,5,256,{11,24,154,3},{6,5,2,5}},{168,4,256,{11,24,154,3},{12,9,5,10}},{192,3,256,{11,27,151,3},{16,10,7,10}},
	{232,2,256,{11,22,156,3},{24,14,10,13}},{280,1,256,{11,26,152,3},{24,19,14,18}},
	{160,5,320,{11,26,200,3},{8,5,2,6}},{208,4,320,{11,25,201,3},{13,9,5,10}},{280,2,320,{11,26,200,3},{24,17,9,17}},
	{192,5,384,{11,27,247,3},{8,6,2,7}},{280,3,384,{11,24,250,3},{16,9,7,10}},{416,1,384,{12,28,245,3},{24,20,14,23}}
};

static const uint8_t ti_delay[16] = { 0,8,4,12,2,10,6,14,1,9,5,13,3,11,7,15 };

static int parity(unsigned v) { v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return (int)(v & 1); }

static void init_tables(void)
{
	pthread_mutex_lock(&tabs_lk);
	if (tabs_ready) { pthread_mutex_unlock(&tabs_lk); return; }
	/* PRS (clause 14.3.2) */
	memset(prs_ref, 0, sizeof prs_ref);
	for (int r = 0; r < 48; r++)
		for (int j = 0; j < 32; j++) {
			int k = t23[r][0] + j;
			int ph = t24[t23[r][1]][j & 15] + t23[r][2];
			static const cf rot[4] = { 1, I, -1, -I };
			prs_ref[(k + 2048) & 2047] = rot[ph & 3];
		}
	/* frequency interleaving (clause 14.6.1) */
	int pi = 0, n = 0;
	for (int i = 0; i < 2048; i++) {
		if (i > 0) pi = (13 * pi + 511) % 2048;
		if (pi >= 256 && pi <= 1792 && pi != 1024) {
			fmap_k[n] = pi - 1024;
			fmap[n] = (pi - 1024 + 2048) & 2047;
			n++;
		}
	}
	/* PRBS (clause 10.1): x^9 + x^5 + 1, all ones */
	unsigned reg = 0x1FF;
	for (size_t i = 0; i < sizeof prbs; i++) {
		unsigned b = ((reg >> 8) ^ (reg >> 4)) & 1;
		reg = ((reg << 1) | b) & 0x1FF;
		prbs[i] = (uint8_t)b;
	}
	/* puncturing vectors: PI adds one more kept bit per group of 4 in the order 0,4,2,6,1,5,3,7 */
	static const int order[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
	for (int p = 1; p <= 24; p++) {
		int m = (p - 1) / 8, r = (p - 1) % 8;
		for (int g = 0; g < 8; g++) {
			int pos = 0;
			while (order[pos] != g) pos++;
			int keep = 1 + m + (pos <= r ? 1 : 0);
			for (int b = 0; b < 4; b++) punct[p][g * 4 + b] = (uint8_t)(b < keep);
		}
	}
	/* convolutional code (clause 11.1.1): 133, 171, 145, 133 octal */
	for (int s = 0; s < 64; s++)
		for (int b = 0; b < 2; b++) {
			unsigned r = ((unsigned)b << 6) | (unsigned)s;
			enc_out[s][b] = (uint8_t)((parity(r & 0133) << 3) | (parity(r & 0171) << 2) | (parity(r & 0145) << 1) | parity(r & 0133));
		}
	for (int i = 0; i < 1024; i++) twid[i] = cexpf(-2.0f * (float)M_PI * I * (float)i / 2048.0f);
	for (int i = 0; i < 2048; i++) {
		int r = 0;
		for (int b = 0; b < 11; b++) if (i & (1 << b)) r |= 1 << (10 - b);
		bitrev[i] = r;
	}
	tabs_ready = 1;
	pthread_mutex_unlock(&tabs_lk);
}

static void fft2048(cf *x)
{
	for (int i = 0; i < 2048; i++) {
		int j = bitrev[i];
		if (j > i) { cf t = x[i]; x[i] = x[j]; x[j] = t; }
	}
	for (int len = 2, step = 1024; len <= 2048; len <<= 1, step >>= 1) {
		int h = len >> 1;
		for (int i = 0; i < 2048; i += len)
			for (int j = 0; j < h; j++) {
				cf w = twid[j * step];
				cf a = x[i + j], b = x[i + j + h] * w;
				x[i + j] = a + b;
				x[i + j + h] = a - b;
			}
	}
}

static void ifft2048(cf *x)
{
	for (int i = 0; i < 2048; i++) x[i] = conjf(x[i]);
	fft2048(x);
	for (int i = 0; i < 2048; i++) x[i] = conjf(x[i]);
}

/* ---------------- CRCs ---------------- */

static uint16_t crc16_ccitt(const uint8_t *p, int n)
{
	uint16_t c = 0xFFFF;
	for (int i = 0; i < n; i++) {
		c ^= (uint16_t)(p[i] << 8);
		for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
	}
	return (uint16_t)~c;
}
static int crc_ok(const uint8_t *p, int n)   /* n includes the 2 CRC bytes */
{
	return n > 2 && crc16_ccitt(p, n - 2) == (uint16_t)((p[n - 2] << 8) | p[n - 1]);
}
static int firecode_ok(const uint8_t *sf)
{
	int nz = 0;
	for (int i = 0; i < 11; i++) nz |= sf[i];
	if (!nz) return 0;
	uint16_t c = 0;
	for (int i = 2; i < 11; i++) {
		c ^= (uint16_t)(sf[i] << 8);
		for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x782F) : (uint16_t)(c << 1);
	}
	return c == (uint16_t)((sf[0] << 8) | sf[1]);
}

/* ---------------- Reed-Solomon RS(120,110) shortened from RS(255,245), TS 102 563 clause 6 ---------------- */

static uint8_t gf_exp[512], gf_log[256];
static void gf_init(void)
{
	int x = 1;
	for (int i = 0; i < 255; i++) {
		gf_exp[i] = (uint8_t)x;
		gf_log[x] = (uint8_t)i;
		x <<= 1;
		if (x & 0x100) x ^= 0x11D;
	}
	for (int i = 255; i < 512; i++) gf_exp[i] = gf_exp[i - 255];
}
static uint8_t gmul(uint8_t a, uint8_t b) { return (a && b) ? gf_exp[gf_log[a] + gf_log[b]] : 0; }
static uint8_t ginv(uint8_t a) { return gf_exp[255 - gf_log[a]]; }

/* c[0..119], c[0] is the highest-degree coefficient. Returns corrected count, -1 uncorrectable. */
static int rs_decode(uint8_t *c)
{
	uint8_t S[10];
	int any = 0;
	for (int i = 0; i < 10; i++) {
		uint8_t s = 0, a = gf_exp[i];
		for (int k = 0; k < 120; k++) s = (uint8_t)(gmul(s, a) ^ c[k]);
		S[i] = s;
		any |= s;
	}
	if (!any) return 0;
	/* Berlekamp-Massey */
	uint8_t L[11] = { 1 }, B[11] = { 1 }, T[11];
	int deg = 0, m = 1;
	uint8_t b = 1;
	for (int r = 0; r < 10; r++) {
		uint8_t d = S[r];
		for (int i = 1; i <= deg; i++) d ^= gmul(L[i], S[r - i]);
		if (d == 0) { m++; continue; }
		uint8_t coef = gmul(d, ginv(b));
		memcpy(T, L, sizeof T);
		for (int i = 0; i + m <= 10; i++) L[i + m] ^= gmul(coef, B[i]);
		if (2 * deg <= r) {
			deg = r + 1 - deg;
			memcpy(B, T, sizeof B);
			b = d;
			m = 1;
		} else m++;
	}
	if (deg > 5) return -1;
	/* Omega = S(x) L(x) mod x^10 */
	uint8_t Om[10] = { 0 };
	for (int i = 0; i < 10; i++)
		for (int j = 0; j <= deg && j <= i; j++) Om[i] ^= gmul(S[i - j], L[j]);
	int found = 0, pos[5];
	uint8_t val[5];
	for (int p = 0; p < 120 && found <= deg; p++) {   /* error at degree p <-> X = alpha^p */
		uint8_t xinv = gf_exp[(255 - p) % 255];
		uint8_t sum = 0, xp = 1;
		for (int i = 0; i <= deg; i++) { sum ^= gmul(L[i], xp); xp = gmul(xp, xinv); }
		if (sum) continue;
		if (found == 5) return -1;
		/* Forney, first consecutive root alpha^0: e = X * Om(X^-1) / L'(X^-1) */
		uint8_t om = 0, dl = 0;
		xp = 1;
		for (int i = 0; i < 10; i++) { om ^= gmul(Om[i], xp); xp = gmul(xp, xinv); }
		xp = 1;
		for (int i = 1; i <= deg; i += 2) {
			dl ^= gmul(L[i], xp);
			xp = gmul(xp, gmul(xinv, xinv));
		}
		if (!dl) return -1;
		pos[found] = 119 - p;
		val[found] = gmul(gmul(gf_exp[p % 255], om), ginv(dl));
		found++;
	}
	if (found != deg) return -1;
	for (int i = 0; i < found; i++) c[pos[i]] ^= val[i];
	return found;
}

/* ---------------- receiver state ---------------- */

typedef struct {
	int used;
	int start, size;          /* CU */
	int uep, index;           /* short form: table index */
	int eep_opt, level;       /* long form: option 0 (A) / 1 (B), level 0..3 */
	int bitrate;
} subch_t;

typedef struct {
	int used;
	uint32_t sid;
	int pd;
	int have_label;
	char label[64], short_label[32];
	int ncomp;
	struct f2lab { uint8_t seg[2][32]; int len[2], have, toggle, count; char label[80], short_label[48]; } f2;
	int comp_tmid, comp_ascty, comp_subch, comp_dscty;   /* primary component */
	int have_comp;
} svc_t;

struct dab {
	pthread_mutex_t lk;
	/* sample buffer */
	cf *buf;
	int fill;
	int odd;                  /* a half IQ pair from the previous chunk */
	uint8_t odd_byte;
	int state, acq;
	double pos;               /* buffer position of the PRS start (frame start + TN) */
	double eps;               /* sampling clock offset (fractional) */
	int trk_n;                /* tracked frames since acquisition: clock loop gear shift */
	double fofs;              /* carrier offset, Hz */
	int int_votes, int_last;
	int lost_frames;
	double level;
	/* demod work */
	cf fbuf[2048], prev[2048];
	int8_t fic[FIC_BITS];
	int8_t *msc;              /* 72 x 3072 soft bits */
	double mer_s, mer_n;
	/* Viterbi */
	int8_t mother[4 * (43776 + 6) + 64];
	uint64_t *vdec;
	uint8_t vbits[43776 + 8];
	/* FIC database */
	subch_t sc[64];
	svc_t sv[DAB_MAX_SERVICES];
	uint16_t eid;
	char ens_label[64];
	int have_ens;
	struct f2lab ens_f2;
	unsigned fib_ok, fib_total, fib_run_bad;
	unsigned frames;
	/* selected service */
	uint32_t sel_sid, cur_sid;
	int cur_start, cur_size, cur_rate, cur_dabplus, cur_uep, cur_index, cur_opt, cur_level;
	int8_t *ti;               /* 16 x size*64 */
	int ti_len;
	unsigned ti_count;
	int lf_bytes;             /* logical frame bytes */
	uint8_t *lf;              /* ring of 5 logical frames (DAB+) */
	unsigned lf_count;
	int sf_sync, sf_phase, sf_badrun;
	uint8_t *sf;              /* super frame work buffer */
	unsigned sf_total, sf_ok, rs_corr, rs_fail, au_total, au_ok, audio_frames;
	int aac_params;           /* last header byte 2 */
	dab_adec *adec;
	int adec_rate, adec_ch;
	char audio_desc[64];
	/* MP2 */
	uint8_t mp2[8192];
	int mp2_fill;
	int mp2_key;              /* sample rate * 4 + channels of the current decoder */
	/* PAD / DLS */
	int xpad_app, xpad_len;   /* application type and sub-field length of the last X-PAD sub-field */
	uint8_t dg[256];
	int dg_fill, dg_app;      /* DLS data group assembly */
	char dls_seg[8][17];
	int dls_seglen[8], dls_have, dls_toggle, dls_charset;
	char dls[260];
	unsigned dls_count;
	int16_t pcm[4096 * 2];
	int16_t last_l, last_r;
	int fade_in;
	dab_audio_cb acb;
	void *auser;
};

/* ---------------- character sets ---------------- */

static int put_utf8(char *o, int cap, int n, unsigned cp)
{
	char t[4];
	int l;
	if (cp < 0x80) { t[0] = (char)cp; l = 1; }
	else if (cp < 0x800) { t[0] = (char)(0xC0 | (cp >> 6)); t[1] = (char)(0x80 | (cp & 63)); l = 2; }
	else { t[0] = (char)(0xE0 | (cp >> 12)); t[1] = (char)(0x80 | ((cp >> 6) & 63)); t[2] = (char)(0x80 | (cp & 63)); l = 3; }
	if (n + l >= cap) return n;
	memcpy(o + n, t, (size_t)l);
	return n + l;
}

/* convert a DAB string (charset per TS 101 756: 0 EBU Latin, 4 ISO 8859-1, 6 UCS-2 BE, 15 UTF-8) */
static void to_utf8(const uint8_t *s, int len, int charset, char *out, int cap)
{
	int n = 0;
	if (charset == 15) {
		for (int i = 0; i < len && n < cap - 1; i++) {
			if (s[i] == 0) break;
			if (s[i] < 0x20) { if (s[i] == 0x0A || s[i] == 0x0B) out[n++] = ' '; continue; }
			out[n++] = (char)s[i];
		}
	} else if (charset == 6) {
		for (int i = 0; i + 1 < len; i += 2) {
			unsigned cp = (unsigned)(s[i] << 8 | s[i + 1]);
			if (!cp) break;
			if (cp < 0x20) cp = (cp == 0x0A || cp == 0x0B) ? ' ' : 0;
			if (cp) n = put_utf8(out, cap, n, cp);
		}
	} else {
		for (int i = 0; i < len; i++) {
			uint8_t ch = s[i];
			if (ch == 0) break;
			if (ch < 0x20) {   /* 0x0A preferred line break, 0x0B end of headline, 0x1F word break */
				if (ch == 0x0A || ch == 0x0B) n = put_utf8(out, cap, n, ' ');
				continue;
			}
			if (charset == 4) { n = put_utf8(out, cap, n, ch); continue; }
			const char *g = ch == 0x8D ? "\xC3\x9F" : rds_g0[ch];   /* EBU Latin 0x8D is sharp s (the RDS table has a Greek beta) */
			int gl = (int)strlen(g);
			if (n + gl < cap) { memcpy(out + n, g, (size_t)gl); n += gl; }
		}
	}
	while (n > 0 && out[n - 1] == ' ') n--;
	out[n] = 0;
}

/* ---------------- Viterbi (K=7, rate 1/4 mother code, soft input) ---------------- */

/* m: 4*(nbits+6) soft values (+ = bit 0, 0 = erasure). Output nbits bits into d->vbits. */
static void viterbi(dab *d, const int8_t *m, int nbits)
{
	int32_t pm[64], np[64];
	int steps = nbits + 6;
	for (int s = 0; s < 64; s++) pm[s] = -100000000;
	pm[0] = 0;
	for (int t = 0; t < steps; t++) {
		const int8_t *x = m + 4 * t;
		int32_t bm[16];
		for (int c = 0; c < 16; c++)
			bm[c] = ((c & 8) ? -x[0] : x[0]) + ((c & 4) ? -x[1] : x[1]) + ((c & 2) ? -x[2] : x[2]) + ((c & 1) ? -x[3] : x[3]);
		uint64_t dec = 0;
		for (int ns = 0; ns < 64; ns++) {
			int b = ns >> 5, p0 = (ns & 31) << 1, p1 = p0 | 1;
			int32_t m0 = pm[p0] + bm[enc_out[p0][b]], m1 = pm[p1] + bm[enc_out[p1][b]];
			if (m1 > m0) { np[ns] = m1; dec |= 1ull << ns; }
			else np[ns] = m0;
		}
		d->vdec[t] = dec;
		int32_t mx = np[0];
		for (int s = 1; s < 64; s++) if (np[s] > mx) mx = np[s];
		for (int s = 0; s < 64; s++) pm[s] = np[s] - mx;
	}
	int s = 0;
	for (int t = steps - 1; t >= 0; t--) {
		if (t < nbits) d->vbits[t] = (uint8_t)(s >> 5);
		int x = (int)((d->vdec[t] >> s) & 1);
		s = ((s & 31) << 1) | x;
	}
}

/* depuncture: segments (L blocks of 128 mother bits with index PI) then the 24-bit tail.
   Returns punctured input bits consumed. */
static int depuncture(const int8_t *in, int inlen, int8_t *out, const int *L, const int *PI, int nseg)
{
	int i = 0, o = 0;
	for (int s = 0; s < nseg; s++)
		for (int b = 0; b < L[s]; b++)
			for (int q = 0; q < 4; q++)
				for (int j = 0; j < 32; j++)
					out[o++] = punct[PI[s]][j] ? (i < inlen ? in[i++] : 0) : 0;
	for (int j = 0; j < 24; j++) out[o++] = vt[j] ? (i < inlen ? in[i++] : 0) : 0;
	return i;
}

/* ---------------- FIG parsing (clauses 5.2, 6, 8) ---------------- */

static svc_t *svc_get(dab *d, uint32_t sid, int create)
{
	for (int i = 0; i < DAB_MAX_SERVICES; i++) if (d->sv[i].used && d->sv[i].sid == sid) return &d->sv[i];
	if (!create) return NULL;
	for (int i = 0; i < DAB_MAX_SERVICES; i++)
		if (!d->sv[i].used) {
			memset(&d->sv[i], 0, sizeof d->sv[i]);
			d->sv[i].used = 1;
			d->sv[i].sid = sid;
			d->sv[i].comp_subch = -1;
			return &d->sv[i];
		}
	return NULL;
}

static int subch_rate(const subch_t *s)
{
	if (s->uep) return uep[s->index].rate;
	static const int a[4] = { 12, 8, 6, 4 }, b[4] = { 27, 21, 18, 15 };
	if (s->eep_opt == 0) return s->size / a[s->level] * 8;
	return s->size / b[s->level] * 32;
}

static void fig0(dab *d, const uint8_t *p, int len)
{
	if (len < 1) return;
	int cn = p[0] >> 7, oe = (p[0] >> 6) & 1, pd = (p[0] >> 5) & 1, ext = p[0] & 31;
	(void)cn;
	const uint8_t *q = p + 1, *e = p + len;
	if (ext == 0 && e - q >= 4) {
		d->eid = (uint16_t)(q[0] << 8 | q[1]);
	} else if (ext == 1 && !oe) {
		while (e - q >= 3) {
			int id = q[0] >> 2, start = ((q[0] & 3) << 8) | q[1];
			subch_t s = { 0 };
			s.used = 1;
			s.start = start;
			if (!(q[2] & 0x80)) {
				if (q[2] & 0x40) { q += 3; continue; }    /* table switch reserved */
				s.uep = 1;
				s.index = q[2] & 63;
				s.size = uep[s.index].size;
				s.level = uep[s.index].level;
				q += 3;
			} else {
				if (e - q < 4) break;
				s.eep_opt = (q[2] >> 4) & 7;
				s.level = (q[2] >> 2) & 3;
				s.size = ((q[2] & 3) << 8) | q[3];
				q += 4;
				if (s.eep_opt > 1 || s.size == 0) continue;
			}
			s.bitrate = subch_rate(&s);
			pthread_mutex_lock(&d->lk);
			d->sc[id] = s;
			pthread_mutex_unlock(&d->lk);
		}
	} else if (ext == 2 && !oe) {
		while (q < e) {
			uint32_t sid;
			if (pd) { if (e - q < 5) break; sid = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]; q += 4; }
			else { if (e - q < 3) break; sid = (uint32_t)q[0] << 8 | q[1]; q += 2; }
			int nc = q[0] & 15;
			q++;
			if (e - q < 2 * nc) break;
			pthread_mutex_lock(&d->lk);
			svc_t *s = svc_get(d, sid, 1);
			for (int i = 0; i < nc; i++, q += 2) {
				int tmid = q[0] >> 6, ty = q[0] & 63, sub = q[1] >> 2, ps = (q[1] >> 1) & 1;
				if (!s || !ps) continue;           /* primary component only */
				s->pd = pd;
				s->ncomp = nc;
				s->comp_tmid = tmid;
				if (tmid == 0) { s->comp_ascty = ty; s->comp_subch = sub; }
				else if (tmid == 1) { s->comp_dscty = ty; s->comp_subch = sub; }
				else s->comp_subch = -1;
				s->have_comp = 1;
			}
			pthread_mutex_unlock(&d->lk);
		}
	}
}

static void fig1(dab *d, const uint8_t *p, int len)
{
	if (len < 1) return;
	int charset = p[0] >> 4, oe = (p[0] >> 3) & 1, ext = p[0] & 7;
	if (oe) return;
	int idlen = (ext == 5) ? 4 : 2;
	if (ext != 0 && ext != 1 && ext != 5) return;
	if (len < 1 + idlen + 18) return;
	const uint8_t *q = p + 1;
	uint32_t id = 0;
	for (int i = 0; i < idlen; i++) id = id << 8 | q[i];
	const uint8_t *lab = q + idlen;
	uint16_t flags = (uint16_t)(lab[16] << 8 | lab[17]);
	char full[64], sh[32];
	to_utf8(lab, 16, charset, full, sizeof full);
	uint8_t sraw[16];
	int sn = 0;
	for (int i = 0; i < 16; i++) if (flags & (0x8000 >> i)) sraw[sn++] = lab[i];
	to_utf8(sraw, sn, charset, sh, sizeof sh);
	pthread_mutex_lock(&d->lk);
	if (ext == 0) {
		snprintf(d->ens_label, sizeof d->ens_label, "%s", full);
		d->have_ens = 1;
		if (!d->eid) d->eid = (uint16_t)id;
	} else {
		svc_t *s = svc_get(d, id, 1);
		if (s) {
			snprintf(s->label, sizeof s->label, "%s", full);
			snprintf(s->short_label, sizeof s->short_label, "%s", sh);
			s->have_label = 1;
			if (ext == 5) s->pd = 1;
		}
	}
	pthread_mutex_unlock(&d->lk);
}

/* FIG type 2 extended labels (clause 5.2.2.3): UTF-8 or UCS-2, up to 2 segments */
static void f2_add(struct f2lab *L, int toggle, int segi, const uint8_t *p, int n)
{
	if (segi > 1 || n <= 0 || n > 32) return;
	if (toggle != L->toggle) { L->toggle = toggle; L->have = 0; }
	memcpy(L->seg[segi], p, (size_t)n);
	L->len[segi] = n;
	L->have |= 1 << segi;
	if (!(L->have & 1) || L->len[0] < 3) return;
	int count = (L->seg[0][0] >> 4) & 7;
	if (count > 1) return;
	int need = (1 << (count + 1)) - 1;
	if ((L->have & need) != need) return;
	uint8_t raw[64];
	int rn = 0;
	for (int i = 0; i <= count; i++) {
		int off = i == 0 ? 3 : 0;
		memcpy(raw + rn, L->seg[i] + off, (size_t)(L->len[i] - off));
		rn += L->len[i] - off;
	}
	int ucs2 = L->seg[0][0] >> 7;
	unsigned flags = (unsigned)(L->seg[0][1] << 8 | L->seg[0][2]);
	char full[80];
	to_utf8(raw, rn, ucs2 ? 6 : 15, full, sizeof full);
	/* abbreviated label: characters (not bytes) whose flag bit is set */
	char sh[48];
	int sn = 0, ci = 0;
	for (int i = 0; full[i] && ci < 16; ci++) {
		int l = 1;
		unsigned char c = (unsigned char)full[i];
		if (c >= 0xF0) l = 4; else if (c >= 0xE0) l = 3; else if (c >= 0xC0) l = 2;
		if ((flags & (0x8000u >> ci)) && sn + l < (int)sizeof sh) { memcpy(sh + sn, full + i, (size_t)l); sn += l; }
		for (int k = 0; k < l && full[i]; k++) i++;
	}
	sh[sn] = 0;
	snprintf(L->label, sizeof L->label, "%s", full);
	snprintf(L->short_label, sizeof L->short_label, "%s", sh);
}

static void fig2(dab *d, const uint8_t *p, int len)
{
	if (len < 1) return;
	int toggle = p[0] >> 7, segi = (p[0] >> 4) & 7, ext = p[0] & 7;
	int idlen = ext == 5 ? 4 : 2;
	if (ext != 0 && ext != 1 && ext != 5) return;
	if (len < 1 + idlen + 1) return;
	uint32_t id = 0;
	for (int i = 0; i < idlen; i++) id = id << 8 | p[1 + i];
	pthread_mutex_lock(&d->lk);
	if (ext == 0) f2_add(&d->ens_f2, toggle, segi, p + 1 + idlen, len - 1 - idlen);
	else {
		svc_t *s = svc_get(d, id, 1);
		if (s) f2_add(&s->f2, toggle, segi, p + 1 + idlen, len - 1 - idlen);
	}
	pthread_mutex_unlock(&d->lk);
}

static void parse_fib(dab *d, const uint8_t *f)
{
	int p = 0;
	while (p < 30) {
		int h = f[p];
		if (h == 0xFF) break;
		int type = h >> 5, len = h & 31;
		if (p + 1 + len > 30) break;
		if (type == 0) fig0(d, f + p + 1, len);
		else if (type == 1) fig1(d, f + p + 1, len);
		else if (type == 2) fig2(d, f + p + 1, len);
		p += 1 + len;
	}
}

static void decode_fic(dab *d)
{
	static const int L[2] = { 21, 3 }, PI[2] = { 16, 15 };
	for (int blk = 0; blk < 4; blk++) {
		depuncture(d->fic + blk * 2304, 2304, d->mother, L, PI, 2);
		viterbi(d, d->mother, 768);
		uint8_t fib[96];
		memset(fib, 0, sizeof fib);
		for (int i = 0; i < 768; i++) fib[i >> 3] |= (uint8_t)((d->vbits[i] ^ prbs[i]) << (7 - (i & 7)));
		for (int f = 0; f < 3; f++) {
			d->fib_total++;
			if (crc_ok(fib + f * 32, 32)) { d->fib_ok++; d->fib_run_bad = 0; parse_fib(d, fib + f * 32); }
			else d->fib_run_bad++;
		}
	}
}

/* ---------------- PAD: X-PAD and dynamic label (clause 7.4) ---------------- */

static void dls_segment(dab *d, const uint8_t *g, int glen)
{
	int t = g[0] >> 7, first = (g[0] >> 6) & 1, last = (g[0] >> 5) & 1, cflag = (g[0] >> 4) & 1;
	if (cflag) {
		if ((g[0] & 15) == 1) {   /* clear display */
			pthread_mutex_lock(&d->lk);
			if (d->dls[0]) { d->dls[0] = 0; d->dls_count++; }
			pthread_mutex_unlock(&d->lk);
		}
		return;
	}
	int n = (g[0] & 15) + 1;
	if (glen < 2 + n + 2) return;
	int seg = first ? 0 : (g[1] >> 4) & 7;
	if (t != d->dls_toggle) { d->dls_toggle = t; d->dls_have = 0; }
	if (first) d->dls_charset = g[1] >> 4;
	memcpy(d->dls_seg[seg], g + 2, (size_t)n);
	d->dls_seglen[seg] = n;
	d->dls_have |= 1 << seg;
	if (last) {
		int need = (1 << (seg + 1)) - 1;
		if ((d->dls_have & need) != need) return;
		uint8_t raw[128];
		int rn = 0;
		for (int i = 0; i <= seg; i++) { memcpy(raw + rn, d->dls_seg[i], (size_t)d->dls_seglen[i]); rn += d->dls_seglen[i]; }
		char txt[260];
		to_utf8(raw, rn, d->dls_charset, txt, sizeof txt);
		pthread_mutex_lock(&d->lk);
		if (strcmp(txt, d->dls)) { snprintf(d->dls, sizeof d->dls, "%s", txt); d->dls_count++; }
		pthread_mutex_unlock(&d->lk);
	}
}

/* data group assembly for the dynamic label (application types 2 start / 3 continuation) */
static void dls_data(dab *d, int start, const uint8_t *p, int n)
{
	if (start) d->dg_fill = 0;
	else if (d->dg_fill <= 0) return;   /* no start seen */
	if (d->dg_fill + n > (int)sizeof d->dg) n = (int)sizeof d->dg - d->dg_fill;
	memcpy(d->dg + d->dg_fill, p, (size_t)n);
	d->dg_fill += n;
	if (d->dg_fill < 2) return;
	int need;
	if (d->dg[0] & 0x10) {
		int cmd = d->dg[0] & 15;   /* 1 clear display (no data), 2 DL Plus (field 3 = length - 1) */
		need = cmd == 2 ? 2 + (d->dg[1] & 15) + 1 + 2 : 4;
	} else need = 2 + (d->dg[0] & 15) + 1 + 2;
	if (d->dg_fill >= need) {
		if (crc_ok(d->dg, need)) dls_segment(d, d->dg, need);
		d->dg_fill = -1;   /* wait for the next start */
	}
}

static void xpad_subfield(dab *d, int app, const uint8_t *p, int n)
{
	if (app == 2) dls_data(d, 1, p, n);
	else if (app == 3) dls_data(d, 0, p, n);
}

/* pad: PAD field in transmission order, plen bytes; the last two are F-PAD. xmax: bytes of
   X-PAD actually available before the F-PAD (DAB+: plen-2; MP2: up to the audio data). */
static void pad_process(dab *d, const uint8_t *pad_end, int xmax)
{
	uint8_t f1 = pad_end[-2], f2 = pad_end[-1];
	if (f1 >> 6) return;                 /* F-PAD type other than 00 */
	int xind = (f1 >> 4) & 3, ci = (f2 >> 1) & 1;
	uint8_t x[200];
	if (xmax > 196) xmax = 196;
	for (int i = 0; i < xmax; i++) x[i] = pad_end[-3 - i];   /* undo the byte reversal */
	if (xind == 1) {                     /* short X-PAD: 4 bytes */
		if (xmax < 4) return;
		if (ci) { d->xpad_app = x[0] & 31; d->xpad_len = 3; xpad_subfield(d, d->xpad_app, x + 1, 3); }
		else if (d->xpad_app == 2 || d->xpad_app == 3) xpad_subfield(d, 3, x, 4);
	} else if (xind == 2) {              /* variable size */
		static const int lens[8] = { 4, 6, 8, 12, 16, 24, 32, 48 };
		if (ci) {
			int napp = 0, apps[4], ln[4], p = 0;
			while (p < 4 && p < xmax) {
				int a = x[p] & 31;
				p++;
				if (a == 0) break;
				apps[napp] = a;
				ln[napp] = lens[x[p - 1] >> 5];
				napp++;
			}
			for (int i = 0; i < napp; i++) {
				if (p + ln[i] > xmax) break;
				int a = apps[i];
				if (a == 3 && !(d->xpad_app == 2 || d->xpad_app == 3)) a = 3;
				xpad_subfield(d, a, x + p, ln[i]);
				d->xpad_app = a;
				d->xpad_len = ln[i];
				p += ln[i];
			}
		} else if ((d->xpad_app == 2 || d->xpad_app == 3) && d->xpad_len > 0 && d->xpad_len <= xmax) {
			xpad_subfield(d, 3, x, d->xpad_len);
		}
	}
}

/* ---------------- audio output ---------------- */

/* Errors are concealed softly: a lost AU/frame fades the last good sample to silence over 5 ms
   instead of a hard cut, and audio that follows a gap fades in over 5 ms. */
#define FADE 240
static void emit_pcm(dab *d, int frames, int rate)
{
	if (frames <= 0) return;
	if (d->fade_in) {
		int n = frames < FADE ? frames : FADE;
		for (int i = 0; i < n; i++) {
			float g = (float)i / FADE;
			d->pcm[2 * i] = (int16_t)(d->pcm[2 * i] * g);
			d->pcm[2 * i + 1] = (int16_t)(d->pcm[2 * i + 1] * g);
		}
		d->fade_in = 0;
	}
	d->last_l = d->pcm[2 * (frames - 1)];
	d->last_r = d->pcm[2 * (frames - 1) + 1];
	d->audio_frames += (unsigned)frames;
	d->adec_rate = rate;
	if (d->acb) d->acb(d->auser, d->pcm, frames, rate, 2);
}

static void emit_silence(dab *d, int frames, int rate)
{
	if (frames > 4096) frames = 4096;
	memset(d->pcm, 0, (size_t)frames * 4);
	int n = frames < FADE ? frames : FADE;
	for (int i = 0; i < n; i++) {
		float g = 1.0f - (float)(i + 1) / FADE;
		d->pcm[2 * i] = (int16_t)(d->last_l * g);
		d->pcm[2 * i + 1] = (int16_t)(d->last_r * g);
	}
	d->fade_in = 1;
	emit_pcm(d, frames, rate);
	d->fade_in = 1;
	d->last_l = d->last_r = 0;
}

/* ---------------- DAB+ super frames (TS 102 563) ---------------- */

static void dabplus_superframe(dab *d, uint8_t *sf, int s)
{
	int total = 110 * s;
	/* header: audio parameters and AU positions */
	int params = sf[2];
	int dac = (params >> 6) & 1, sbr = (params >> 5) & 1, stereo = (params >> 4) & 1, ps = (params >> 3) & 1;
	int naus = sbr ? (dac ? 3 : 2) : (dac ? 6 : 4);
	int start[7];
	start[0] = naus == 2 ? 5 : naus == 3 ? 6 : naus == 4 ? 8 : 11;
	for (int n = 1; n < naus; n++) {
		int bit = 24 + 12 * (n - 1), by = bit >> 3;
		int v = (bit & 7) ? ((sf[by] & 15) << 8) | sf[by + 1] : (sf[by] << 4) | (sf[by + 1] >> 4);
		start[n] = v;
	}
	start[naus] = total;
	if (params != d->aac_params || !d->adec) {
		dab_adec_free(d->adec);
		d->adec = dab_adec_new_aac(dac, sbr, ps, stereo);
		d->aac_params = params;
		pthread_mutex_lock(&d->lk);
		snprintf(d->audio_desc, sizeof d->audio_desc, "%s %d kHz %s%s", sbr ? (ps ? "HE-AAC v2" : "HE-AAC") : "AAC-LC",
			dac ? 48 : 32, stereo ? "stereo" : "mono", ps ? " (PS)" : "");
		pthread_mutex_unlock(&d->lk);
	}
	int rate = dac ? 48000 : 32000;
	int au_frames = sbr ? 1920 : 960;
	for (int n = 0; n < naus; n++) {
		int a = start[n], b = start[n + 1];
		d->au_total++;
		if (b - a < 3 || b > total || a < start[0]) { emit_silence(d, au_frames, rate); continue; }
		if (!crc_ok(sf + a, b - a)) { emit_silence(d, au_frames, rate); continue; }
		d->au_ok++;
		const uint8_t *au = sf + a;
		int alen = b - a - 2;
		/* PAD: a data_stream_element() first in the raw_data_block (TS 102 563 clause 5.4.3) */
		if ((au[0] >> 5) == 4 && alen >= 3) {
			/* id_syn_ele(3) element_instance_tag(4) data_byte_align_flag(1) count(8) [esc_count(8)] */
			int cnt = au[1], off = 2;
			if (cnt == 255) { cnt += au[2]; off = 3; }
			if (cnt >= 2 && off + cnt <= alen) pad_process(d, au + off + cnt, cnt - 2);
		}
		int got = -1, r = rate;
		if (d->adec) got = dab_adec_decode(d->adec, au, alen, d->pcm, 4096, &r);
		if (got > 0) emit_pcm(d, got, r);
		else if (got < 0) emit_silence(d, au_frames, rate);
	}
}

static int superframe_try(dab *d, int fix)
{
	int s = d->cur_rate / 8, n = 120 * s;
	(void)n;
	if (!fix) return firecode_ok(d->sf);
	int bad = 0, corr = 0;
	uint8_t cw[120];
	for (int j = 0; j < s; j++) {
		for (int k = 0; k < 120; k++) cw[k] = d->sf[j + k * s];
		int r = rs_decode(cw);
		if (r < 0) { bad++; continue; }
		if (r > 0) {
			corr += r;
			for (int k = 0; k < 120; k++) d->sf[j + k * s] = cw[k];
		}
	}
	d->rs_corr += (unsigned)corr;
	d->rs_fail += (unsigned)bad;
	return firecode_ok(d->sf);
}

static void assemble_sf(dab *d)
{
	int fb = d->lf_bytes;
	for (int i = 0; i < 5; i++) {
		unsigned idx = (d->lf_count - 5 + (unsigned)i) % 5;
		memcpy(d->sf + i * fb, d->lf + idx * (unsigned)fb, (size_t)fb);
	}
}

static void dabplus_frame(dab *d, const uint8_t *bytes)
{
	int fb = d->lf_bytes;
	memcpy(d->lf + (d->lf_count % 5) * (unsigned)fb, bytes, (size_t)fb);
	d->lf_count++;
	if (d->lf_count < 5) return;
	int s = d->cur_rate / 8;
	if (!d->sf_sync) {
		assemble_sf(d);
		int ok = superframe_try(d, 0);
		if (!ok) {
			unsigned c = d->rs_corr, f = d->rs_fail;
			assemble_sf(d);
			ok = superframe_try(d, 1);
			d->rs_corr = c; d->rs_fail = f;   /* do not count search attempts */
		}
		if (!ok) return;
		d->sf_sync = 1;
		d->sf_phase = (int)(d->lf_count % 5);
		d->sf_badrun = 0;
	} else if ((int)(d->lf_count % 5) != d->sf_phase) return;
	assemble_sf(d);
	d->sf_total++;
	if (superframe_try(d, 1)) {
		d->sf_ok++;
		d->sf_badrun = 0;
		dabplus_superframe(d, d->sf, s);
	} else {
		if (d->adec) {   /* keep the audio clock running: 120 ms of silence */
			int r = (d->aac_params >> 6) & 1 ? 48000 : 32000;
			emit_silence(d, r * 6 / 100, r);
			emit_silence(d, r * 6 / 100, r);
		}
		if (++d->sf_badrun >= 10) d->sf_sync = 0;
	}
}

/* ---------------- DAB audio: MPEG-1/2 Layer II ---------------- */

static int mp2_header(const uint8_t *h, int *len, int *rate, int *ch, int *br)
{
	static const short br1[16] = { 0,32,48,56,64,80,96,112,128,160,192,224,256,320,384,0 };
	static const short br2[16] = { 0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0 };
	static const int fs1[4] = { 44100, 48000, 32000, 0 }, fs2[4] = { 22050, 24000, 16000, 0 };
	if (h[0] != 0xFF || (h[1] & 0xF6) != 0xF4) return 0;
	int id = (h[1] >> 3) & 1, bi = h[2] >> 4, fi = (h[2] >> 2) & 3, pad = (h[2] >> 1) & 1, mode = h[3] >> 6;
	int b = id ? br1[bi] : br2[bi], f = id ? fs1[fi] : fs2[fi];
	if (!b || !f) return 0;
	*len = 144000 * b / f + pad;
	*rate = f;
	*ch = mode == 3 ? 1 : 2;
	*br = b;
	return 1;
}

static void mp2_frame(dab *d, const uint8_t *fr, int len, int rate, int ch, int br)
{
	int key = rate * 4 + ch;
	if (!d->adec || key != d->mp2_key) {
		dab_adec_free(d->adec);
		d->adec = dab_adec_new_mp2(rate, ch);
		d->mp2_key = key;
		pthread_mutex_lock(&d->lk);
		snprintf(d->audio_desc, sizeof d->audio_desc, "MPEG Layer II %d kbit/s %d kHz %s", br, rate / 1000, ch == 2 ? "stereo" : "mono");
		pthread_mutex_unlock(&d->lk);
	}
	d->au_total++;
	d->au_ok++;
	/* PAD at the end of the frame: ... X-PAD | ScF-CRC | F-PAD (2 bytes) */
	int lsf = rate < 32000;
	int crc_len = (lsf || br / ch >= 56) ? 4 : 2;
	int xmax = len - 4 - 2 - crc_len - 32;   /* keep clear of the header and the start of the audio data */
	if (xmax > 0) {
		/* the F-PAD is the last two bytes; X-PAD ends just before the ScF-CRC */
		uint8_t tmp[200 + 2];
		int xm = xmax > 196 ? 196 : xmax;
		memcpy(tmp, fr + len - 2 - crc_len - xm, (size_t)xm);
		tmp[xm] = fr[len - 2];
		tmp[xm + 1] = fr[len - 1];
		pad_process(d, tmp + xm + 2, xm);
	}
	int r = rate, got = -1;
	if (d->adec) got = dab_adec_decode(d->adec, fr, len, d->pcm, 4096, &r);
	if (got > 0) emit_pcm(d, got, r);
	else if (got < 0) emit_silence(d, 1152, rate);
}

static void mp2_bytes(dab *d, const uint8_t *p, int n)
{
	if (d->mp2_fill + n > (int)sizeof d->mp2) d->mp2_fill = 0;
	memcpy(d->mp2 + d->mp2_fill, p, (size_t)n);
	d->mp2_fill += n;
	int i = 0;
	for (;;) {
		int len, rate, ch, br;
		while (i + 4 <= d->mp2_fill && !mp2_header(d->mp2 + i, &len, &rate, &ch, &br)) i++;
		if (i + 4 > d->mp2_fill) break;
		if (i + len + 4 > d->mp2_fill) break;           /* wait for the frame and the next header */
		int l2, r2, c2, b2;
		if (!mp2_header(d->mp2 + i + len, &l2, &r2, &c2, &b2) || r2 != rate) { i++; continue; }
		mp2_frame(d, d->mp2 + i, len, rate, ch, br);
		i += len;
	}
	if (i > 0) { memmove(d->mp2, d->mp2 + i, (size_t)(d->mp2_fill - i)); d->mp2_fill -= i; }
}

/* ---------------- MSC: one CIF of the selected sub-channel ---------------- */

static void msc_reset(dab *d)
{
	free(d->ti); d->ti = NULL;
	free(d->lf); d->lf = NULL;
	free(d->sf); d->sf = NULL;
	dab_adec_free(d->adec); d->adec = NULL;
	d->cur_sid = 0;
	d->ti_count = 0;
	d->lf_count = 0;
	d->sf_sync = 0;
	d->aac_params = -1;
	d->mp2_fill = 0;
	d->mp2_key = 0;
	d->xpad_app = 0; d->xpad_len = 0;
	d->dg_fill = -1;
	d->dls_have = 0; d->dls_toggle = -1;
	d->sf_total = d->sf_ok = d->rs_corr = d->rs_fail = d->au_total = d->au_ok = d->audio_frames = 0;
	pthread_mutex_lock(&d->lk);
	d->dls[0] = 0;
	d->audio_desc[0] = 0;
	pthread_mutex_unlock(&d->lk);
}

/* (re)configure for the selected service when the FIC knows it */
static void msc_config(dab *d)
{
	if (d->sel_sid == 0) { if (d->cur_sid) msc_reset(d); return; }
	pthread_mutex_lock(&d->lk);
	svc_t *s = svc_get(d, d->sel_sid, 0);
	subch_t sc = { 0 };
	int ok = 0, plus = 0;
	if (s && s->have_comp && s->comp_subch >= 0 && d->sc[s->comp_subch].used) {
		sc = d->sc[s->comp_subch];
		ok = s->comp_tmid == 0;
		plus = s->comp_ascty == 63;
	}
	pthread_mutex_unlock(&d->lk);
	if (!ok) { if (d->cur_sid) msc_reset(d); return; }
	if (d->cur_sid == d->sel_sid && sc.start == d->cur_start && sc.size == d->cur_size && sc.bitrate == d->cur_rate &&
	    sc.uep == d->cur_uep && sc.index == d->cur_index && sc.level == d->cur_level && sc.eep_opt == d->cur_opt) return;
	msc_reset(d);
	if (sc.bitrate <= 0 || sc.start + sc.size > 864) return;
	d->cur_sid = d->sel_sid;
	d->cur_start = sc.start; d->cur_size = sc.size; d->cur_rate = sc.bitrate;
	d->cur_uep = sc.uep; d->cur_index = sc.index; d->cur_level = sc.level; d->cur_opt = sc.eep_opt;
	d->cur_dabplus = plus;
	d->ti_len = sc.size * 64;
	d->ti = calloc(16, (size_t)d->ti_len);
	d->lf_bytes = sc.bitrate * 3;
	d->lf = calloc(5, (size_t)d->lf_bytes);
	d->sf = calloc(5, (size_t)d->lf_bytes);
}

static void msc_cif(dab *d, const int8_t *cif)
{
	if (!d->cur_sid || !d->ti) return;
	int n = d->ti_len;
	int8_t *slot = d->ti + (size_t)(d->ti_count & 15) * (size_t)n;
	memcpy(slot, cif + d->cur_start * 64, (size_t)n);
	d->ti_count++;
	if (d->ti_count < 16) return;
	/* time de-interleaving (clause 12, table 21): bit i waits 15 - delay(i mod 16) more CIFs */
	static int8_t deint[864 * 64];
	unsigned now = d->ti_count - 1;
	for (int i = 0; i < n; i++) {
		unsigned src = (now - (15u - ti_delay[i & 15])) & 15;
		deint[i] = d->ti[(size_t)src * (size_t)n + (size_t)i];
	}
	int Ls[4], PIs[4], nseg;
	int nbits = d->cur_rate * 24;
	if (d->cur_uep) {
		const uep_t *u = &uep[d->cur_index];
		nseg = 0;
		for (int k = 0; k < 4; k++) if (u->L[k]) { Ls[nseg] = u->L[k]; PIs[nseg] = u->PI[k]; nseg++; }
	} else if (d->cur_opt == 0) {
		int nn = d->cur_rate / 8;
		static const int pa1[4] = { 24, 14, 8, 3 }, pa2[4] = { 23, 13, 7, 2 };
		switch (d->cur_level) {
		case 0: Ls[0] = 6 * nn - 3; Ls[1] = 3; break;
		case 1: if (nn == 1) { Ls[0] = 5; Ls[1] = 1; } else { Ls[0] = 2 * nn - 3; Ls[1] = 4 * nn + 3; } break;
		case 2: Ls[0] = 6 * nn - 3; Ls[1] = 3; break;
		default: Ls[0] = 4 * nn - 3; Ls[1] = 2 * nn + 3; break;
		}
		PIs[0] = pa1[d->cur_level]; PIs[1] = pa2[d->cur_level];
		if (d->cur_level == 1 && nn == 1) { PIs[0] = 13; PIs[1] = 12; }
		nseg = 2;
	} else {
		int nn = d->cur_rate / 32;
		static const int pb1[4] = { 10, 6, 4, 2 }, pb2[4] = { 9, 5, 3, 1 };
		Ls[0] = 24 * nn - 3; Ls[1] = 3;
		PIs[0] = pb1[d->cur_level]; PIs[1] = pb2[d->cur_level];
		nseg = 2;
	}
	depuncture(deint, n, d->mother, Ls, PIs, nseg);
	viterbi(d, d->mother, nbits);
	static uint8_t bytes[43776 / 8 + 8];
	int nb = nbits / 8;
	memset(bytes, 0, (size_t)nb);
	for (int i = 0; i < nbits; i++) bytes[i >> 3] |= (uint8_t)((d->vbits[i] ^ prbs[i]) << (7 - (i & 7)));
	if (d->cur_dabplus) dabplus_frame(d, bytes);
	else mp2_bytes(d, bytes, nb);
}

/* ---------------- OFDM ---------------- */

/* FFT of the useful part of symbol l (0 = PRS) with carrier offset removal and fractional timing
   correction; result in d->fbuf (bins). */
static void ofdm_fft(dab *d, double frame_pos, int l)
{
	double st = frame_pos + (double)l * TS * (1.0 + d->eps) + TG - WIN_ADV;
	int s0 = (int)floor(st);
	double frac = st - s0;
	double w = -2.0 * M_PI * d->fofs / DAB_FS;
	double ph = w * (s0 - frame_pos);
	double complex rot = cexp(I * ph), step = cexp(I * w);
	const cf *x = d->buf + s0;
	for (int n = 0; n < 2048; n++) {
		d->fbuf[n] = x[n] * (cf)rot;
		rot *= step;
		if ((n & 255) == 255) rot /= cabs(rot);
	}
	fft2048(d->fbuf);
	if (frac > 1e-6) {
		/* the window started frac samples early: bin k carries exp(-j 2pi k frac / N) */
		for (int k = -768; k <= 768; k++) {
			if (!k) continue;
			float a = (float)(2.0 * M_PI * k * frac / 2048.0);
			d->fbuf[(k + 2048) & 2047] *= cexpf(I * a);
		}
	}
}

/* carrier-frequency residual from the cyclic prefix of symbols 1..75 (Hz) */
static double cp_residual(dab *d, double frame_pos)
{
	double w = -2.0 * M_PI * d->fofs / DAB_FS;
	double complex acc = 0;
	for (int l = 1; l < NSYM; l++) {
		int s0 = (int)floor(frame_pos + (double)l * TS * (1.0 + d->eps));
		double complex a = 0;
		for (int n = 32; n < TG - 32; n += 2) {
			cf u = d->buf[s0 + n], v = d->buf[s0 + n + TU];
			a += u * conjf(v);
		}
		acc += a;
	}
	/* x[n] conj(x[n+N]) has angle -2pi f N / fs on the raw samples; remove the known part */
	double ang = carg(acc * cexp(-I * w * TU));
	return -ang / (2.0 * M_PI) * (DAB_FS / (double)TU);
}

static int int_offset(dab *d, int range, double *quality)
{
	/* metric over adjacent-carrier products, insensitive to timing (clause 14.3.2 PRS) */
	double best = -1, second = -1;
	int bs = 0;
	for (int s = -range; s <= range; s++) {
		double complex acc = 0;
		for (int k = -768; k < 768; k++) {
			if (k == 0 || k == -1) continue;
			cf r0 = d->fbuf[(k + s + 2048) & 2047], r1 = d->fbuf[(k + 1 + s + 2048) & 2047];
			cf p0 = prs_ref[(k + 2048) & 2047], p1 = prs_ref[(k + 1 + 2048) & 2047];
			acc += r0 * conjf(r1) * conjf(p0 * conjf(p1));
		}
		double m = cabs(acc);
		if (m > best) { second = best; best = m; bs = s; }
		else if (m > second) second = m;
	}
	if (quality) *quality = second > 0 ? best / second : 99;
	return bs;
}

/* timing error of the PRS (samples, + = frame is later than assumed); peak/mean in *q */
static double prs_timing(dab *d, double *q)
{
	cf h[2048];
	for (int i = 0; i < 2048; i++) h[i] = d->fbuf[i] * conjf(prs_ref[i]);
	ifft2048(h);
	float mag[2048], mx = 0, mean = 0;
	int mi = 0;
	for (int i = 0; i < 2048; i++) {
		mag[i] = crealf(h[i]) * crealf(h[i]) + cimagf(h[i]) * cimagf(h[i]);
		mean += mag[i];
		if (mag[i] > mx) { mx = mag[i]; mi = i; }
	}
	mean /= 2048;
	/* earliest strong path: look back up to 400 samples for a path >= 1/4 of the strongest (power) */
	for (int b = 400; b > 0; b--) {
		int j = (mi - b + 2048) & 2047;
		if (mag[j] >= 0.25f * mx) {
			int k = j;
			while (mag[(k + 1) & 2047] > mag[k]) k = (k + 1) & 2047;   /* climb to its local peak */
			mi = k;
			break;
		}
	}
	double y0 = sqrt(mag[(mi + 2047) & 2047]), y1 = sqrt(mag[mi]), y2 = sqrt(mag[(mi + 1) & 2047]);
	double den = y0 - 2 * y1 + y2, off = den != 0 ? 0.5 * (y0 - y2) / den : 0;
	if (off > 0.5) off = 0.5;
	if (off < -0.5) off = -0.5;
	double m = mi + off;
	if (m >= 1024) m -= 2048;
	if (q) *q = mean > 0 ? mx / mean : 0;
	return m - WIN_ADV;
}

static int search_null(dab *d)
{
	enum { B = 64, W = TN / B };
	int nb = (TF + TN) / B + W;
	static float e[(TF + TN) / 64 + TN / 64 + 4];
	double tot = 0;
	for (int i = 0; i < nb; i++) {
		float s = 0;
		const cf *x = d->buf + i * B;
		for (int n = 0; n < B; n++) s += crealf(x[n]) * crealf(x[n]) + cimagf(x[n]) * cimagf(x[n]);
		e[i] = s;
		tot += s;
	}
	double avg = tot / nb * W;
	double win = 0, best = 1e30;
	int bi = 0;
	for (int i = 0; i < W; i++) win += e[i];
	for (int i = 0; i + W <= nb; i++) {
		if (i > 0) win += e[i + W - 1] - e[i - 1];
		if (i <= TF / B && win < best) { best = win; bi = i; }
	}
	if (best > 0.4 * avg) return -1;
	return bi * B;
}

static void discard(dab *d, int n)
{
	if (n <= 0) return;
	if (n > d->fill) n = d->fill;
	memmove(d->buf, d->buf + n, sizeof(cf) * (size_t)(d->fill - n));
	d->fill -= n;
	d->pos -= n;
}

static void process_frame(dab *d)
{
	double q;
	if (d->acq) {
		/* acquisition: fractional, then integer frequency offset, then timing */
		for (int it = 0; it < 2; it++) d->fofs += cp_residual(d, d->pos);
		ofdm_fft(d, d->pos, 0);
		double iq;
		int s = int_offset(d, 35, &iq);
		d->fofs += s * 1000.0;
		ofdm_fft(d, d->pos, 0);
		double err = prs_timing(d, &q);
		if (q < 25 || iq < 1.3) { d->state = ST_SEARCH; discard(d, (int)d->pos - TN / 2); return; }
		d->pos += err;
		d->fofs += cp_residual(d, d->pos);
		d->acq = 0;
		d->int_votes = 0;
	}
	ofdm_fft(d, d->pos, 0);
	double err = prs_timing(d, &q);
	/* integer offset watch */
	{
		int s = int_offset(d, 3, NULL);
		if (s != 0 && s == d->int_last) d->int_votes++;
		else d->int_votes = 0;
		d->int_last = s;
		if (d->int_votes >= 3) { d->fofs += s * 1000.0; d->int_votes = 0; }
	}
	/* a clean PRS gives a channel impulse peak hundreds of times the mean; noise alone ~8-10 */
	if (q < 20) {
		if (++d->lost_frames >= 3) { d->state = ST_SEARCH; d->lost_frames = 0; discard(d, (int)d->pos - TN / 2); return; }
	} else {
		d->lost_frames = 0;
		d->pos += err;   /* also follows sample drops in the stream */
		if (fabs(err) < 30) {
			/* timing is corrected fully each frame, so err = clock error x TF: a fast integral gain
			   first (50 ppm learnt in a few frames), then a slow one against noise */
			double k = d->trk_n < 6 ? 0.5 : d->trk_n < 24 ? 0.2 : 0.05;
			d->trk_n++;
			d->eps += k * err / TF;
			if (d->eps > 2e-4) d->eps = 2e-4;
			if (d->eps < -2e-4) d->eps = -2e-4;
		}
	}
	d->fofs += 0.3 * cp_residual(d, d->pos);
	/* level */
	{
		double p = 0;
		int s0 = (int)d->pos;
		for (int n = 0; n < 4096; n++) p += crealf(d->buf[s0 + n]) * crealf(d->buf[s0 + n]) + cimagf(d->buf[s0 + n]) * cimagf(d->buf[s0 + n]);
		d->level = 10 * log10(p / 4096 + 1e-12);
	}
	/* demodulate */
	ofdm_fft(d, d->pos, 0);
	memcpy(d->prev, d->fbuf, sizeof d->prev);
	double ms = 0, mn = 0;
	for (int l = 1; l < NSYM; l++) {
		ofdm_fft(d, d->pos, l);
		static cf y[NC];
		double sa = 0;
		for (int n = 0; n < NC; n++) {
			int b = fmap[n];
			y[n] = d->fbuf[b] * conjf(d->prev[b]);
			sa += fabsf(crealf(y[n])) + fabsf(cimagf(y[n]));
		}
		memcpy(d->prev, d->fbuf, sizeof d->prev);
		float scale = sa > 0 ? (float)(2.0 * NC / sa * 60.0) : 0;   /* mean |re| -> 60 (bench: best of 45/60/90 at 5-6 dB SNR) */
		int8_t *o = (l <= 3) ? d->fic + (l - 1) * 2 * NC : d->msc + (l - 4) * 2 * NC;
		for (int n = 0; n < NC; n++) {
			float re = crealf(y[n]) * scale, im = cimagf(y[n]) * scale;
			o[n] = (int8_t)(re > 127 ? 127 : re < -127 ? -127 : lrintf(re));
			o[n + NC] = (int8_t)(im > 127 ? 127 : im < -127 ? -127 : lrintf(im));
			float ar = fabsf(re), ai = fabsf(im), m = 0.5f * (ar + ai);
			ms += 2.0 * m * m;
			mn += 0.5 * (ar - ai) * (ar - ai);
		}
	}
#ifdef DAB_TRACE
	fprintf(stderr, "frame %u err %+.2f q %.1f fofs %.1f eps %.2fppm MER %.1f fib_ok %u\n", d->frames, err, q, d->fofs, d->eps * 1e6, 10 * log10(ms / (mn + 1e-9)), d->fib_ok);
#endif
	d->mer_s = 0.9 * d->mer_s + 0.1 * ms;
	d->mer_n = 0.9 * d->mer_n + 0.1 * mn;
	d->frames++;
	decode_fic(d);
	msc_config(d);
	for (int c = 0; c < 4; c++) msc_cif(d, d->msc + c * CIF_BITS);
	/* next frame */
	d->pos += TF * (1.0 + d->eps);
}

static void run(dab *d)
{
	for (;;) {
		if (d->state == ST_SEARCH) {
			if (d->fill < TF + TN + 4 * TS) return;
			int p = search_null(d);
			if (p < 0) { discard(d, TF); continue; }
			discard(d, p - 1024);
			d->pos = 1024 + TN;
			d->state = ST_TRACK; d->trk_n = 0;
			d->acq = 1;
			continue;
		}
		int need = (int)d->pos + NSYM * TS + 1500;
		if (d->fill < need) return;
		if (d->pos < TN / 2 + 600) { d->state = ST_SEARCH; continue; }
		process_frame(d);
		if (d->state == ST_TRACK) discard(d, (int)d->pos - TN - 700);
	}
}

void dab_process(dab *d, const unsigned char *iq, int len)
{
	static float lut[256];
	static int lut_ok;
	if (!lut_ok) { for (int i = 0; i < 256; i++) lut[i] = ((float)i - 127.4f) / 128.0f; lut_ok = 1; }
	int i = 0;
	if (d->odd && len > 0) {
		if (d->fill < BUFN) d->buf[d->fill++] = lut[d->odd_byte] + I * lut[iq[0]];
		d->odd = 0;
		i = 1;
	}
	while (i + 1 < len) {
		int room = BUFN - d->fill;
		if (room <= 0) { run(d); room = BUFN - d->fill; if (room <= 0) discard(d, TF); continue; }
		int pairs = (len - i) / 2;
		if (pairs > room) pairs = room;
		cf *o = d->buf + d->fill;
		for (int k = 0; k < pairs; k++, i += 2) o[k] = lut[iq[i]] + I * lut[iq[i + 1]];
		d->fill += pairs;
		run(d);
	}
	if (i < len) { d->odd = 1; d->odd_byte = iq[i]; }
}

/* ---------------- public API ---------------- */

dab *dab_new(void)
{
	init_tables();
	if (!gf_log[2]) gf_init();
	dab *d = calloc(1, sizeof *d);
	if (!d) return NULL;
	pthread_mutex_init(&d->lk, NULL);
	d->buf = malloc(sizeof(cf) * BUFN);
	d->msc = malloc(72 * 2 * NC);
	d->vdec = malloc(sizeof(uint64_t) * (43776 + 16));
	if (!d->buf || !d->msc || !d->vdec) { dab_free(d); return NULL; }
	dab_reset(d);
	return d;
}

void dab_reset(dab *d)
{
	msc_reset(d);
	pthread_mutex_lock(&d->lk);
	d->fill = 0; d->odd = 0;
	d->state = ST_SEARCH; d->acq = 1;
	d->pos = 0; d->eps = 0; d->fofs = 0;
	d->lost_frames = 0;
	memset(d->sc, 0, sizeof d->sc);
	memset(d->sv, 0, sizeof d->sv);
	d->eid = 0; d->ens_label[0] = 0; d->have_ens = 0;
	memset(&d->ens_f2, 0, sizeof d->ens_f2);
	d->fib_ok = d->fib_total = d->fib_run_bad = 0;
	d->frames = 0;
	d->mer_s = d->mer_n = 0;
	d->cur_sid = 0;
	pthread_mutex_unlock(&d->lk);
}

void dab_free(dab *d)
{
	if (!d) return;
	dab_adec_free(d->adec);
	free(d->ti); free(d->lf); free(d->sf);
	free(d->buf); free(d->msc); free(d->vdec);
	pthread_mutex_destroy(&d->lk);
	free(d);
}

void dab_set_audio_cb(dab *d, dab_audio_cb cb, void *user) { d->acb = cb; d->auser = user; }
void dab_select_service(dab *d, uint32_t sid) { d->sel_sid = sid; }

static int svc_is_audio(const svc_t *s) { return s->have_comp && s->comp_tmid == 0 && !s->pd; }

void dab_get_status(dab *d, dab_status *s)
{
	memset(s, 0, sizeof *s);
	pthread_mutex_lock(&d->lk);
	s->sync = d->state == ST_TRACK && !d->acq ? (d->fib_ok > 0 && d->fib_run_bad < 24 ? 2 : 1) : 0;
	s->freq_offset_hz = d->fofs;
	s->clock_ppm = d->eps * 1e6;
	s->snr_db = d->mer_n > 0 ? 10 * log10(d->mer_s / d->mer_n) : 0;
	s->level_db = d->level;
	s->frames = d->frames;
	s->fib_ok = d->fib_ok; s->fib_total = d->fib_total;
	s->eid = d->eid;
	snprintf(s->ensemble, sizeof s->ensemble, "%s", d->ens_f2.label[0] ? d->ens_f2.label : d->ens_label);
	for (int i = 0; i < DAB_MAX_SERVICES; i++) if (d->sv[i].used && svc_is_audio(&d->sv[i])) s->nservices++;
	s->sel_sid = d->cur_sid;
	s->sel_dabplus = d->cur_dabplus;
	s->sf_total = d->sf_total; s->sf_ok = d->sf_ok;
	s->rs_corrected = d->rs_corr; s->rs_failed = d->rs_fail;
	s->au_total = d->au_total; s->au_ok = d->au_ok;
	s->audio_frames = d->audio_frames;
	s->audio_rate = d->adec_rate;
	s->audio_channels = 2;
	snprintf(s->audio_desc, sizeof s->audio_desc, "%s", d->audio_desc);
	snprintf(s->dls, sizeof s->dls, "%s", d->dls);
	s->dls_count = d->dls_count;
	pthread_mutex_unlock(&d->lk);
}

int dab_get_services(dab *d, dab_service *out, int max, int with_data)
{
	int n = 0;
	pthread_mutex_lock(&d->lk);
	for (int i = 0; i < DAB_MAX_SERVICES && n < max; i++) {
		svc_t *s = &d->sv[i];
		if (!s->used || !s->have_comp) continue;
		int audio = svc_is_audio(s);
		if (!audio && !with_data) continue;
		dab_service *o = &out[n++];
		memset(o, 0, sizeof *o);
		o->sid = s->sid;
		if (s->f2.label[0]) {   /* extended (UTF-8/UCS-2) label wins: it can carry every Lithuanian letter */
			snprintf(o->label, sizeof o->label, "%s", s->f2.label);
			snprintf(o->short_label, sizeof o->short_label, "%s", s->f2.short_label[0] ? s->f2.short_label : s->short_label);
		} else if (s->have_label) {
			snprintf(o->label, sizeof o->label, "%s", s->label);
			snprintf(o->short_label, sizeof o->short_label, "%s", s->short_label);
		} else snprintf(o->label, sizeof o->label, "%04X", (unsigned)s->sid);
		o->subch = s->comp_subch;
		o->is_data = !audio;
		o->dabplus = audio ? (s->comp_ascty == 63 ? 1 : s->comp_ascty == 0 ? 0 : -1) : -1;
		if (s->comp_subch >= 0 && d->sc[s->comp_subch].used) {
			subch_t *c = &d->sc[s->comp_subch];
			o->start_cu = c->start; o->size_cu = c->size; o->bitrate = c->bitrate;
			o->prot_uep = c->uep;
			o->prot_level = c->uep ? c->level : c->level + 1 + (c->eep_opt ? 4 : 0);
		}
	}
	pthread_mutex_unlock(&d->lk);
	/* sort by label */
	for (int i = 1; i < n; i++)
		for (int j = i; j > 0 && strcmp(out[j - 1].label, out[j].label) > 0; j--) {
			dab_service t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
		}
	return n;
}

/* Band III, clause 15 / table: 5A .. 13F */
static const struct { const char *n; uint32_t khz; } chans[] = {
	{"5A",174928},{"5B",176640},{"5C",178352},{"5D",180064},{"6A",181936},{"6B",183648},{"6C",185360},{"6D",187072},
	{"7A",188928},{"7B",190640},{"7C",192352},{"7D",194064},{"8A",195936},{"8B",197648},{"8C",199360},{"8D",201072},
	{"9A",202928},{"9B",204640},{"9C",206352},{"9D",208064},{"10A",209936},{"10B",211648},{"10C",213360},{"10D",215072},
	{"11A",216928},{"11B",218640},{"11C",220352},{"11D",222064},{"12A",223936},{"12B",225648},{"12C",227360},{"12D",229072},
	{"13A",230784},{"13B",232496},{"13C",234208},{"13D",235776},{"13E",237488},{"13F",239200}
};
int dab_channel_count(void) { return (int)(sizeof chans / sizeof chans[0]); }
const char *dab_channel_name(int i) { return (i >= 0 && i < dab_channel_count()) ? chans[i].n : ""; }
uint32_t dab_channel_freq(int i) { return (i >= 0 && i < dab_channel_count()) ? chans[i].khz * 1000u : 0; }
