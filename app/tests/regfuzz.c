/* regfuzz – reverse-engineering scan of undocumented RTL2832U demodulator registers for DVB-T sensitivity.
 *
 *   regfuzz MHZ [ms-per-measurement] [first-addr] [last-addr]       (addresses as 0x1xx / 0x2xx)
 *
 * 1. Map: read pages 1 and 2, find writable bytes (write a flipped bit, read back, restore). Known registers that
 *    the driver programs (IF, bandwidth, resampler, reset/I2C, ADC mode) are skipped.
 * 2. For every writable byte and every bit: measure the baseline, flip the bit, soft-reset the demodulator, wait for
 *    lock, measure, restore. Score = pre-Reed-Solomon BER (and lock share) of the trial vs the baseline measured
 *    right before it, so slow signal drift cancels. If the demodulator does not come back, it is fully re-initialised.
 * 3. Every trial is logged to regfuzz.log (one line per trial) and candidates (BER ratio < 0.8 with lock kept)
 *    are listed at the end for confirmation with long A/B runs (dvbbench).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include "../Core/dvbcore.h"

static dvb_ctx *c;
static uint32_t FREQ;
static int MS = 2000;
static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static int rd(int a) { return dvb_demod_field(c, a, 7, 0, -1); }
static void wr(int a, int v) { dvb_demod_field(c, a, 7, 0, v); }
static int fsm(void) { return dvb_demod_field(c, 0x351, 6, 3, -1); }
static void soft_reset(void) { dvb_restart_acquisition(c); }

static int wait_lock(int ms) { for (int t = 0; t < ms; t += 50) { if (fsm() == 11) return 1; usleep(50000); } return 0; }

typedef struct { double ber, lock, mer; } m_t;
static m_t measure(int ms)
{
	static const double cst[4] = {87659938, 87659938, 87885178, 88241743};
	m_t m = {0}; int n = 0, nm = 0;
	for (int t = 0; t < ms; t += 100, n++) {
		usleep(100000);
		int l = fsm() == 11;
		m.lock += l;
		m.ber += l ? dvb_demod_field(c, 0x34e, 15, 0, -1) : 65535;
		int raw = dvb_demod_field(c, 0x40c, 15, 0, -1);
		if (raw > 0) { m.mer += (cst[0] / 16777216.0 - log10(raw)) * 10.0; nm++; }
	}
	if (n) { m.ber /= n; m.lock /= n; }
	m.mer = nm ? m.mer / nm : NAN;
	return m;
}

static void reinit(void)
{
	char err[64];
	dvb_close(c);
	c = dvb_open(0, -1, 0, err, sizeof err);
	if (!c) { fprintf(stderr, "reopen failed: %s\n", err); exit(1); }
	dvb_tune(c, FREQ, 8000000, 4000);
	wait_lock(3000);
}

static int skip(int a)
{
	if (a == 0x100 || a == 0x101) return 1;                 /* soft reset, I2C repeater */
	if (a >= 0x115 && a <= 0x13b) return 1;                 /* spectrum inversion, IF frequency, bandwidth table */
	if (a >= 0x19d && a <= 0x1a2) return 1;                 /* carrier offset ratio, resampler */
	if (a == 0x1b1) return 1;                               /* baseband input mode */
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: regfuzz MHZ [ms] [first] [last]\n"); return 1; }
	FREQ = (uint32_t)(atof(argv[1]) * 1e6);
	if (argc > 2) MS = atoi(argv[2]);
	int first = argc > 3 ? (int)strtol(argv[3], NULL, 0) : 0x102, last = argc > 4 ? (int)strtol(argv[4], NULL, 0) : 0x2ff;
	char err[64];
	c = dvb_open(0, -1, 0, err, sizeof err);
	if (!c) { printf("open: %s\n", err); return 1; }
	dvb_tune(c, FREQ, 8000000, 4000);
	wait_lock(3000);
	m_t b0 = measure(MS * 2);
	printf("%.1f MHz baseline: lock %.0f%%, preRS-BER %.0f, MER %.1f dB\n", FREQ / 1e6, b0.lock * 100, b0.ber, b0.mer);
	fflush(stdout);

	/* 1. writable map */
	int wa[512], nw = 0;
	for (int a = first; a <= last; a++) {
		if (skip(a) || (a & 0xff) == 0xff) continue;
		int o = rd(a);
		wr(a, o ^ 0x01);
		int r1 = rd(a);
		wr(a, o);
		int r2 = rd(a);
		if (r1 == (o ^ 0x01) && r2 == o) wa[nw++] = a;
	}
	soft_reset(); if (!wait_lock(3000)) reinit();
	printf("writable bytes: %d\n", nw);
	fflush(stdout);

	FILE *log = fopen("regfuzz.log", "a");
	if (log) fprintf(log, "# %ld %.1f MHz, %d ms, baseline lock %.2f BER %.0f MER %.2f\n", (long)time(NULL), FREQ / 1e6, MS, b0.lock, b0.ber, b0.mer);
	typedef struct { int a, bit, v; double ratio, dlock, dmer; } cand_t;
	cand_t cand[256]; int nc = 0;
	double t0 = now();
	for (int i = 0; i < nw; i++) {
		int a = wa[i], o = rd(a);
		for (int bit = 0; bit < 8; bit++) {
			m_t b = measure(MS);                            /* baseline right before the trial */
			int v = o ^ (1 << bit);
			wr(a, v);
			soft_reset();
			wait_lock(1500);
			m_t m = measure(MS);
			wr(a, o);
			soft_reset();
			if (!wait_lock(3000)) { reinit(); o = rd(a); }
			double ratio = b.ber > 0 ? m.ber / b.ber : (m.ber > 0 ? 9 : 1);
			if (log) { fprintf(log, "0x%03x bit %d %02x->%02x base lock %.2f ber %.0f mer %.2f | trial lock %.2f ber %.0f mer %.2f | ratio %.3f\n",
				a, bit, o, v, b.lock, b.ber, b.mer, m.lock, m.ber, m.mer, ratio); fflush(log); }
			if (ratio < 0.8 && m.lock >= b.lock - 0.05 && nc < 256) {
				cand[nc++] = (cand_t){a, bit, v, ratio, m.lock - b.lock, m.mer - b.mer};
				printf("  candidate 0x%03x bit %d (%02x->%02x): BER x%.2f, lock %+.0f%%, MER %+.2f dB\n", a, bit, o, v, ratio, (m.lock - b.lock) * 100, m.mer - b.mer);
				fflush(stdout);
			}
		}
		double el = now() - t0;
		printf("[%d/%d] 0x%03x done, %.0f min elapsed, ~%.0f min left\n", i + 1, nw, a, el / 60, el / (i + 1) * (nw - i - 1) / 60);
		fflush(stdout);
	}
	printf("\nCANDIDATES (%d):\n", nc);
	for (int k = 0; k < nc; k++)
		printf("  r 0x%03x bit %d -> %02x : BER x%.2f, lock %+.0f%%, MER %+.2f dB\n", cand[k].a, cand[k].bit, cand[k].v, cand[k].ratio, cand[k].dlock * 100, cand[k].dmer);
	if (log) fclose(log);
	dvb_close(c);
	return 0;
}
