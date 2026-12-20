/*
 * ism - 433/868 MHz ISM band device decoder (OOK + FSK pulses). GPL-2.0-or-later
 */
#include "ism.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

typedef float complex cf;

#define ISM_FS 240000.0
#define TO_US(n) ((float)((n) * 1e6 / ISM_FS))
#define MAXP 2000                 /* pulses per package */
#define FBUF 60000                /* FSK capture: 250 ms of one carrier burst */
#define PKG_END (ISM_FS * 0.020)  /* 20 ms of silence ends a package */
#define MAXROWS 64
#define ROWBITS 256

typedef struct { int n; uint8_t b[ROWBITS / 8]; } row;

struct ism {
	uint32_t freq;
	/* level detector */
	float e1, e2, floor, peak;
	int init, high;
	long run, lowsave;
	cf prev;
	/* FSK capture during one carrier burst */
	int fn;
	float fbuf[FBUF];
	/* current OOK package */
	int inpkg, np;
	float pul[MAXP], gap[MAXP];
	/* duplicate suppression (devices repeat each message) */
	char last[192];
	double lastt;
};

ism *ism_new(uint32_t freq)
{
	ism *s = calloc(1, sizeof *s);
	if (s) s->freq = freq;
	return s;
}

void ism_free(ism *s) { free(s); }

/* ----------------------------- helpers ----------------------------- */

static int fcmp(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

typedef struct { float c; int n; } clu;

/* 1-D clustering of durations: split the sorted list where one value is >1.3x the previous */
static int cluster(const float *v, int n, clu *out, int maxc)
{
	static float t[MAXP];
	if (n <= 0) return 0;
	memcpy(t, v, n * sizeof *t);
	qsort(t, n, sizeof *t, fcmp);
	int k = 0;
	double sum = t[0];
	int cnt = 1;
	for (int i = 1; i < n; i++) {
		if (t[i] > t[i - 1] * 1.3f && k + 1 < maxc) {
			out[k].c = (float)(sum / cnt); out[k].n = cnt; k++;
			sum = 0; cnt = 0;
		}
		sum += t[i]; cnt++;
	}
	out[k].c = (float)(sum / cnt); out[k].n = cnt;
	return k + 1;
}

static int getbit(const row *r, int i) { return (r->b[i >> 3] >> (7 - (i & 7))) & 1; }
static void putbit(row *r, int v)
{
	if (r->n >= ROWBITS) return;
	if (v) r->b[r->n >> 3] |= (uint8_t)(0x80 >> (r->n & 7));
	r->n++;
}
static uint32_t field(const row *r, int start, int len)
{
	uint32_t v = 0;
	for (int i = 0; i < len; i++) v = (v << 1) | (uint32_t)getbit(r, start + i);
	return v;
}
static int rows_equal(const row *a, const row *b)
{
	if (a->n != b->n) return 0;
	for (int i = 0; i < a->n; i++) if (getbit(a, i) != getbit(b, i)) return 0;
	return 1;
}
static void row_hex(const row *r, char *out, int sz)
{
	int o = 0;
	for (int i = 0; i < r->n && o < sz - 1; i += 4) {
		int v = 0;
		for (int k = 0; k < 4; k++) v = (v << 1) | (i + k < r->n ? getbit(r, i + k) : 0);
		out[o++] = "0123456789abcdef"[v];
	}
	out[o] = 0;
}

static void emit_item(ism *s, int kind, uint32_t id, const char *title, const char *text,
                      double v1, double v2, ism_emit emit, void *user)
{
	double now = (double)time(NULL);
	if (!strcmp(text, s->last) && now - s->lastt < 3) return;   /* repeated transmission */
	snprintf(s->last, sizeof s->last, "%s", text);
	s->lastt = now;
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = now;
	it.kind = kind;
	it.id = id;
	it.v1 = v1; it.v2 = v2;
	it.v3 = (double)s->freq;
	snprintf(it.title, sizeof it.title, "%s", title);
	snprintf(it.text, sizeof it.text, "%s", text);
	emit(user, &it);
}

/* ------------------------- protocol decoders ------------------------- */

/* EV1527 (and PT2262 tri-state): PWM, 24 bits, long pulse = 1, short:long ~ 1:3,
   a sync pulse with a ~31T gap separates repeats. */
static int dec_ev1527(ism *s, row *r, int count, float tshort, float tlong, ism_emit emit, void *user)
{
	row x = *r;
	if (x.n == 25 && !getbit(&x, 24)) x.n = 24;   /* trailing sync pulse */
	if (x.n != 24 || count < 2) return 0;
	float ratio = tlong / tshort;
	if (ratio < 2.0f || ratio > 4.5f) return 0;
	uint32_t id = field(&x, 0, 20), key = field(&x, 20, 4);
	char tri[13]; int triok = 1;
	for (int i = 0; i < 12; i++) {
		int a = getbit(&x, 2 * i), b = getbit(&x, 2 * i + 1);
		tri[i] = (!a && !b) ? '0' : (a && b) ? '1' : (!a && b) ? 'F' : (triok = 0, '?');
	}
	tri[12] = 0;
	char text[192];
	int o = snprintf(text, sizeof text, "Remote / sensor EV1527: id %05X, key %X (T %.0f us)", id, key, tshort);
	if (triok) snprintf(text + o, sizeof text - o, "; PT2262 code %s", tri);
	emit_item(s, SDR_IT_LOG, id, "EV1527", text, 0, 0, emit, user);
	return 1;
}

/* Nexus / compatible thermo-hygrometers: PPM, 36 bits
   IIIIIIII B x CC TTTTTTTTTTTT 1111 HHHHHHHH  (temp signed, 0.1 C) */
static int dec_nexus(ism *s, row *r, int count, ism_emit emit, void *user)
{
	if (r->n != 36 || count < 2 || field(r, 24, 4) != 0xF) return 0;
	uint32_t id = field(r, 0, 8);
	int batt = getbit(r, 8), ch = (int)field(r, 10, 2) + 1;
	int t = (int)field(r, 12, 12); if (t & 0x800) t -= 0x1000;
	int hum = (int)field(r, 28, 8);
	double temp = t / 10.0;
	if (temp < -40 || temp > 70 || hum > 100) return 0;
	char title[32], text[192];
	snprintf(title, sizeof title, "Nexus %u ch%d", id, ch);
	if (hum > 0) snprintf(text, sizeof text, "Nexus thermometer id %u ch %d: %.1f C, %d %%%s", id, ch, temp, hum, batt ? "" : ", battery low");
	else snprintf(text, sizeof text, "Nexus thermometer id %u ch %d: %.1f C%s", id, ch, temp, batt ? "" : ", battery low");
	emit_item(s, SDR_IT_SENSOR, (id << 8) | (uint32_t)ch, title, text, temp, hum > 0 ? hum : -1, emit, user);
	return 1;
}

/* Prologue / compatible: PPM, 36 bits
   TTTT(type 5|9) IIIIIIII B b CC TTTTTTTTTTTT HHHHHHHH (temp signed 0.1 C, hum > 100 = none) */
static int dec_prologue(ism *s, row *r, int count, ism_emit emit, void *user)
{
	if (r->n != 36 || count < 2) return 0;
	uint32_t type = field(r, 0, 4);
	if (type != 5 && type != 9) return 0;
	uint32_t id = field(r, 4, 8);
	int batt = getbit(r, 12), btn = getbit(r, 13), ch = (int)field(r, 14, 2) + 1;
	int t = (int)field(r, 16, 12); if (t & 0x800) t -= 0x1000;
	int hum = (int)field(r, 28, 8);
	double temp = t / 10.0;
	if (temp < -40 || temp > 70) return 0;
	char title[32], text[192];
	snprintf(title, sizeof title, "Prologue %u ch%d", id, ch);
	int o = snprintf(text, sizeof text, "Prologue thermometer id %u ch %d: %.1f C", id, ch, temp);
	if (hum <= 100) o += snprintf(text + o, sizeof text - o, ", %d %%", hum);
	if (batt) o += snprintf(text + o, sizeof text - o, ", battery low");
	if (btn) snprintf(text + o, sizeof text - o, ", button");
	emit_item(s, SDR_IT_SENSOR, (id << 8) | (uint32_t)ch, title, text, temp, hum <= 100 ? hum : -1, emit, user);
	return 1;
}

/* --------------------------- analyser --------------------------- */

enum { MOD_NONE, MOD_PWM, MOD_PPM, MOD_NRZ };

static void analyse(ism *s, const float *pul, const float *gap, int n, int fsk, ism_emit emit, void *user)
{
	if (n < 12) return;
	clu pc[8], gc[8];
	int npc = cluster(pul, n, pc, 8);
	int ngc = cluster(gap, n - 1, gc, 8);           /* last gap = package end */

	/* row-break gaps: the widest jump (>=1.6x) between gap clusters whose upper side is a minority */
	float brk = 1e30f;
	{
		float best = 0;
		int above = 0;
		for (int k = ngc - 1; k >= 1; k--) {
			above += gc[k].n;
			float ratio = gc[k].c / gc[k - 1].c;
			if (ratio >= 1.6f && above * 4 <= n - 1 && ratio >= best) {
				best = ratio;
				brk = sqrtf(gc[k].c * gc[k - 1].c);
			}
		}
	}
	/* major clusters (>=10 %) */
	int mp = 0, mg = 0, pidx[8], gidx[8];
	for (int k = 0; k < npc; k++) if (pc[k].n * 10 >= n) pidx[mp++] = k;
	int ndg = 0;
	for (int k = 0; k < ngc; k++) if (gc[k].c < brk) ndg += gc[k].n;
	for (int k = 0; k < ngc; k++) if (gc[k].c < brk && gc[k].n * 10 >= ndg) gidx[mg++] = k;
	if (mp == 0 || mg == 0) return;

	/* period regularity for PWM (pulse + data gap ~ constant) */
	double ps = 0, ps2 = 0; int pn = 0;
	for (int i = 0; i < n - 1; i++) if (gap[i] < brk) { double p = pul[i] + gap[i]; ps += p; ps2 += p * p; pn++; }
	double pcv = pn > 2 ? sqrt(fmax(0, ps2 / pn - (ps / pn) * (ps / pn))) / (ps / pn) : 1;

	int mod = MOD_NONE;
	float thr = 0, ts = 0, tl = 0;
	if (mp == 2 && (mg == 1 || pcv < 0.15)) {
		mod = MOD_PWM; ts = pc[pidx[0]].c; tl = pc[pidx[1]].c; thr = sqrtf(ts * tl);
	} else if (mp == 1 && mg == 2) {
		mod = MOD_PPM; ts = gc[gidx[0]].c; tl = gc[gidx[1]].c; thr = sqrtf(ts * tl);
	} else if (mp <= 3 && mg <= 3) {
		float T = fminf(pc[pidx[0]].c, gc[gidx[0]].c);  /* NRZ: all durations ~ multiples of T */
		int ok = T > 20;
		for (int k = 0; k < mp && ok; k++) { float m = pc[pidx[k]].c / T; ok = fabsf(m - roundf(m)) < 0.25f; }
		for (int k = 0; k < mg && ok; k++) { float m = gc[gidx[k]].c / T; ok = fabsf(m - roundf(m)) < 0.25f; }
		if (ok) {                                       /* every duration, not just cluster centres */
			int good = 0, tot = 0;
			for (int i = 0; i < n; i++) {
				float q = pul[i] / T; tot++; good += q < 16.5f && fabsf(q - roundf(q)) < 0.25f;
				if (i < n - 1 && gap[i] < brk) { q = gap[i] / T; tot++; good += q < 16.5f && fabsf(q - roundf(q)) < 0.25f; }
			}
			if (good * 10 >= tot * 9) { mod = MOD_NRZ; ts = T; }
		}
	}
	if (mod == MOD_NONE) return;

	/* slice bit rows */
	static row rows[MAXROWS];
	int nr = 0;
	memset(&rows[0], 0, sizeof rows[0]);
	for (int i = 0; i < n && nr < MAXROWS; i++) {
		int last = i == n - 1, isbrk = last || gap[i] >= brk;
		row *r = &rows[nr];
		if (mod == MOD_PWM) putbit(r, pul[i] > thr);
		else if (mod == MOD_PPM) { if (!isbrk) putbit(r, gap[i] > thr); }
		else {
			int c1 = (int)lroundf(pul[i] / ts);
			for (int k = 0; k < c1; k++) putbit(r, 1);
			if (!isbrk) { int c0 = (int)lroundf(gap[i] / ts); for (int k = 0; k < c0; k++) putbit(r, 0); }
		}
		if (isbrk) {
			if (r->n >= 12) { nr++; if (nr < MAXROWS) memset(&rows[nr], 0, sizeof rows[nr]); }
			else memset(r, 0, sizeof *r);
		}
	}
	if (nr == 0) return;

	/* the most repeated row */
	int best = 0, bestc = 0;
	for (int i = 0; i < nr; i++) {
		int c = 0;
		for (int j = 0; j < nr; j++) c += rows_equal(&rows[i], &rows[j]);
		if (c > bestc) { bestc = c; best = i; }
	}
	row *r = &rows[best];

	if (mod == MOD_PWM && !fsk && dec_ev1527(s, r, bestc, ts, tl, emit, user)) return;
	if (mod == MOD_PPM && !fsk && (dec_nexus(s, r, bestc, emit, user) || dec_prologue(s, r, bestc, emit, user))) return;

	/* unknown device: only if the same code repeats and the timing is plausible. Live test
	 * (2026-12-19): single FSK "frames" with 8-12 us pulses came from noise every few seconds. */
	if (bestc < 2 || ts < 30.0f) return;
	char hex[80], text[192];
	row_hex(r, hex, sizeof hex);
	static const char *mn[] = { "", "PWM", "PPM", "NRZ" };
	if (mod == MOD_NRZ)
		snprintf(text, sizeof text, "Unknown %s %s device, bit %.0f us: %d bits x%d = %s", fsk ? "FSK" : "OOK", mn[mod], ts, r->n, bestc, hex);
	else
		snprintf(text, sizeof text, "Unknown %s %s device, %.0f/%.0f us: %d bits x%d = %s (long = 1)", fsk ? "FSK" : "OOK", mn[mod], ts, tl, r->n, bestc, hex);
	emit_item(s, SDR_IT_LOG, 0, "Unknown", text, 0, 0, emit, user);
}

/* frequency trace of one long carrier burst -> FSK pulse train (high tone = pulse) */
static void fsk_burst(ism *s, ism_emit emit, void *user)
{
	int n = s->fn;
	if (n < 480) return;                          /* < 2 ms: not a data burst */
	static float tmp[FBUF / 4 + 1];
	int m = 0;
	for (int i = 10; i < n - 10; i += 4) tmp[m++] = s->fbuf[i];
	if (m < 20) return;
	qsort(tmp, m, sizeof *tmp, fcmp);
	float flo = tmp[m / 5], fhi = tmp[m * 4 / 5], d = fhi - flo;
	if (d < 0.2f) return;                         /* < ~7.6 kHz shift: plain OOK carrier */
	float mid = (flo + fhi) / 2, hy = d * 0.15f;
	static float P[MAXP], G[MAXP];
	int np = 0, level = -1;
	long runlen = 0;
	for (int i = 10; i < n - 10; i++) {
		float v = (s->fbuf[i - 1] + s->fbuf[i] + s->fbuf[i + 1]) / 3;
		int nl = level;
		if (level != 1 && v > mid + hy) nl = 1;
		else if (level != 0 && v < mid - hy) nl = 0;
		if (nl != level) {
			if (level == 1 && np < MAXP) { P[np] = TO_US(runlen); G[np] = 0; }
			else if (level == 0 && np < MAXP && runlen && P[np] > 0) { G[np] = TO_US(runlen); np++; }
			if (nl == 1 && np < MAXP) P[np] = 0;
			level = nl; runlen = 0;
		}
		runlen++;
	}
	if (level == 1 && np < MAXP) { P[np] = TO_US(runlen); G[np] = 0; np++; }
	if (np >= 16) analyse(s, P, G, np, 1, emit, user);
}

/* ------------------------------ detector ------------------------------ */

static void end_package(ism *s, ism_emit emit, void *user)
{
	if (s->np > 0) { s->gap[s->np - 1] = TO_US(s->run); analyse(s, s->pul, s->gap, s->np, 0, emit, user); }
	s->inpkg = 0; s->np = 0;
}

void ism_sample(ism *s, cf z, ism_emit emit, void *user)
{
	float e = cabsf(z);
	float m = (e + s->e1 + s->e2) * (1.0f / 3);
	s->e2 = s->e1; s->e1 = e;
	float f = cargf(z * conjf(s->prev));
	s->prev = z;
	if (!s->init) { s->floor = m + 1e-6f; s->init = 1; }
	s->run++;

	if (!s->high) {
		if (m > s->floor * 4.0f) {                     /* rising edge: +12 dB over the floor */
			s->high = 1; s->lowsave = s->run; s->run = 0; s->peak = m; s->fn = 0;
			return;
		}
		s->floor += (m - s->floor) * 0.0005f;
		if (s->inpkg && s->run > PKG_END) end_package(s, emit, user);
		return;
	}
	if (m > s->peak) s->peak = m;
	if (s->fn < FBUF) s->fbuf[s->fn++] = f;
	float lo = fmaxf(s->floor * 2.5f, s->peak * 0.15f);
	if (m >= lo) return;
	/* falling edge */
	s->high = 0;
	if (s->run < 3) { s->run += s->lowsave; return; }  /* glitch: resume the gap */
	if (!s->inpkg) { s->inpkg = 1; s->np = 0; }
	else s->gap[s->np - 1] = TO_US(s->lowsave);
	s->pul[s->np] = TO_US(s->run);
	s->gap[s->np] = 0;
	s->np++;
	if (s->run > 480) fsk_burst(s, emit, user);
	s->run = 0;
	if (s->np >= MAXP) end_package(s, emit, user);
}
