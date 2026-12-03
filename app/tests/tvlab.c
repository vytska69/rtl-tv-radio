/* tvlab – signal lab for weak DVB-T multiplexes.
 *
 * Tries tuner (R820T/R828D) and RTL2832 demodulator settings one knob at a time (coordinate descent)
 * and keeps whatever lowers the packet error rate (PER), then the pre-Reed-Solomon bit error count
 * (BER, a finer measure that still moves when PER is stuck at 0 % or 100 %), then raises CNR.
 *
 *   tvlab MHZ [seconds-per-point] [passes] [only-knob-name]
 *
 * Knobs:
 *   lna, mix, vga      – tuner gain stages (manual indexes 0..15)
 *   lo                 – tuner LO offset (signal moved inside the IF filter / away from spurs)
 *   lpf, filtcal, hpf  – tuner IF filter: low-pass narrowing, low-pass fine calibration, high-pass corner
 *   filtgain           – tuner IF filter gain bit
 *   imrph, imrgn       – tuner image-rejection phase/gain trim (image = RF + 9.14 MHz: a neighbour mux there is noise)
 *   dagc               – demodulator digital AGC target
 *   trkp, trki, crthd  – demodulator tracking loops (narrower = less phase noise, slower)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <time.h>
#include "../Core/dvbcore.h"

typedef enum { K_LNA, K_MIX, K_TUNER, K_DEMOD, K_LO } kind_t;
typedef struct {
	const char *name; kind_t kind;
	int reg, mask, shift;       /* tuner: reg, mask, shift of the value; demod: addr, msb, lsb */
	int vals[64]; int nvals;
	int cur;                    /* current/best value */
} knob_t;

static dvb_ctx *c;
static uint32_t FREQ, BW = 8000000;
static knob_t K[32]; static int NK;
static int SECS = 4;

static void add(const char *n, kind_t k, int reg, int mask, int shift, int from, int to, int step)
{
	knob_t *q = &K[NK++];
	memset(q, 0, sizeof *q);
	q->name = n; q->kind = k; q->reg = reg; q->mask = mask; q->shift = shift;
	for (int v = from; (step > 0 ? v <= to : v >= to) && q->nvals < 64; v += step) q->vals[q->nvals++] = v;
}

static int lna_v = 10, mix_v = 10;

static void apply(knob_t *q, int v)
{
	switch (q->kind) {
	case K_LNA: lna_v = v; dvb_set_lna_mix(c, lna_v, mix_v); break;
	case K_MIX: mix_v = v; dvb_set_lna_mix(c, lna_v, mix_v); break;
	case K_TUNER: dvb_tuner_reg(c, q->reg, v << q->shift, q->mask); break;
	case K_DEMOD: dvb_demod_field(c, q->reg, q->mask, q->shift, v); break;
	case K_LO: break;
	}
}

static int lo_off(void) { for (int i = 0; i < NK; i++) if (K[i].kind == K_LO) return K[i].cur; return 0; }

/* (re)tune and re-apply everything (tuning resets the image-rejection registers) */
static void retune(void)
{
	dvb_tune_offset(c, FREQ, BW, lo_off(), 3000);
	for (int i = 0; i < NK; i++) if (K[i].kind != K_LO) apply(&K[i], K[i].cur);
	dvb_restart_acquisition(c);
}

typedef struct { double per, ber, cnr, lock; } meas_t;

static meas_t measure(int secs)
{
	meas_t m = {0};
	dvb_signal s;
	/* wait for lock (max 3 s), then settle */
	for (int t = 0; t < 30; t++) { dvb_get_signal(c, &s); if (s.locked) break; usleep(100000); }
	usleep(700000);
	dvb_get_signal(c, &s);          /* resets the PER window */
	int n = secs * 2, nc = 0;
	for (int i = 0; i < n; i++) {
		usleep(500000);
		dvb_get_signal(c, &s);
		m.per += s.per; m.ber += s.ber; m.lock += s.locked;
		if (s.has_signal) { m.cnr += s.cnr; nc++; }
	}
	m.per /= n; m.ber /= n; m.lock /= n; m.cnr = nc ? m.cnr / nc : 0;
	return m;
}

/* lower is better */
static double score(meas_t m) { return m.per * 100.0 * 1000.0 + m.ber + (1 - m.lock) * 1e6 - m.cnr; }
static int better(meas_t a, meas_t b)   /* a clearly better than b? */
{
	if (a.lock < b.lock - 0.2) return 0;
	if (a.per < b.per - 0.04) return 1;
	if (a.per > b.per + 0.04) return 0;
	if (b.ber > 0 && a.ber < b.ber * 0.85) return 1;
	if (a.ber > b.ber * 1.15) return 0;
	return a.cnr > b.cnr + 0.5;
}

static void show(const char *what, meas_t m)
{
	printf("%-22s errors %5.1f %%  BER %7.0f  CNR %5.1f dB  lock %3.0f %%\n", what, m.per * 100, m.ber, m.cnr, m.lock * 100);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: tvlab MHZ [secs] [passes] [knob]\n"); return 1; }
	FREQ = (uint32_t)(atof(argv[1]) * 1e6);
	if (argc > 2) SECS = atoi(argv[2]);
	int passes = argc > 3 ? atoi(argv[3]) : 1;
	const char *only = argc > 4 ? argv[4] : NULL;
	char err[64];
	c = dvb_open(0, 496, 0, err, sizeof err);
	if (!c) { printf("open: %s\n", err); return 1; }
	dvb_tune(c, FREQ, BW, 3000);

	/* knobs; start values = what the app uses (manual 49.6 dB -> LNA/mixer from the tuner) */
	add("lna", K_LNA, 0, 0, 0, 15, 4, -1);
	add("mix", K_MIX, 0, 0, 0, 15, 4, -1);
	add("vga", K_TUNER, 0x0c, 0x0f, 0, 4, 15, 1);
	add("lo", K_LO, 0, 0, 0, -400000, 400000, 100000);
	add("lpf", K_TUNER, 0x0b, 0xe0, 5, 0, 3, 1);
	add("filtcal", K_TUNER, 0x0a, 0x0f, 0, 0, 15, 1);
	add("hpf", K_TUNER, 0x0b, 0x0f, 0, 0, 15, 1);
	add("filtgain", K_TUNER, 0x0a, 0x10, 4, 0, 1, 1);
	add("imrph", K_TUNER, 0x08, 0x3f, 0, 0, 63, 4);
	add("imrgn", K_TUNER, 0x09, 0x3f, 0, 0, 63, 4);
	add("dagc", K_DEMOD, 0x112, 7, 0, 0x10, 0x70, 0x08);
	add("trkp", K_DEMOD, 0x16f, 2, 0, 0, 7, 1);
	add("trki", K_DEMOD, 0x170, 5, 3, 0, 7, 1);
	add("crthd", K_DEMOD, 0x176, 7, 6, 0, 3, 1);

	int r5 = dvb_tuner_reg(c, 0x05, -1, 0), r7 = dvb_tuner_reg(c, 0x07, -1, 0);
	lna_v = r5 & 0x0f; mix_v = r7 & 0x0f;
	for (int i = 0; i < NK; i++) {
		knob_t *q = &K[i];
		switch (q->kind) {
		case K_LNA: q->cur = lna_v; break;
		case K_MIX: q->cur = mix_v; break;
		case K_TUNER: q->cur = (dvb_tuner_reg(c, q->reg, -1, 0) & q->mask) >> q->shift; break;
		case K_DEMOD: q->cur = dvb_demod_field(c, q->reg, q->mask, q->shift, -1); break;
		case K_LO: q->cur = 0; break;
		}
	}
	int base[32];
	for (int i = 0; i < NK; i++) base[i] = K[i].cur;
	printf("%.1f MHz, %d s per point. Start:", FREQ / 1e6, SECS);
	for (int i = 0; i < NK; i++) printf(" %s=%d", K[i].name, K[i].cur);
	printf("\n");

	retune();
	meas_t best = measure(SECS * 2);
	show("baseline", best);

	for (int p = 0; p < passes; p++) {
		for (int i = 0; i < NK; i++) {
			knob_t *q = &K[i];
			if (only && strcmp(only, q->name)) continue;
			int keep = q->cur;
			for (int j = 0; j < q->nvals; j++) {
				int v = q->vals[j];
				if (v == keep) continue;
				q->cur = v;
				if (q->kind == K_LO) retune(); else { apply(q, v); if (q->kind == K_DEMOD) dvb_restart_acquisition(c); }
				meas_t m = measure(SECS);
				char lbl[40]; snprintf(lbl, sizeof lbl, "  %s=%d", q->name, v);
				show(lbl, m);
				if (better(m, best)) {
					/* confirm with a second, longer measurement */
					meas_t m2 = measure(SECS * 2);
					if (better(m2, best) || score(m2) < score(best)) {
						best = m2; keep = v;
						snprintf(lbl, sizeof lbl, "* %s=%d kept", q->name, v);
						show(lbl, best);
					}
				}
			}
			q->cur = keep;
			if (q->kind == K_LO) retune(); else { apply(q, keep); if (q->kind == K_DEMOD) dvb_restart_acquisition(c); }
		}
	}

	/* final A/B: baseline vs best, alternating, longer */
	int bestv[32];
	for (int i = 0; i < NK; i++) bestv[i] = K[i].cur;
	meas_t A = {0}, B = {0};
	for (int r = 0; r < 2; r++) {
		for (int i = 0; i < NK; i++) K[i].cur = base[i];
		retune(); meas_t a = measure(SECS * 3);
		for (int i = 0; i < NK; i++) K[i].cur = bestv[i];
		retune(); meas_t b = measure(SECS * 3);
		A.per += a.per / 2; A.ber += a.ber / 2; A.cnr += a.cnr / 2; A.lock += a.lock / 2;
		B.per += b.per / 2; B.ber += b.ber / 2; B.cnr += b.cnr / 2; B.lock += b.lock / 2;
	}
	printf("\nRESULT\n");
	show("app settings", A);
	show("best found", B);
	printf("changed:");
	for (int i = 0; i < NK; i++) if (bestv[i] != base[i]) printf(" %s %d->%d", K[i].name, base[i], bestv[i]);
	printf("\n");
	dvb_close(c);
	return 0;
}
