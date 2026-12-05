/* dvbbench – A/B benchmark of RTL2832 demodulator configurations on a real multiplex.
 *
 *   dvbbench MHZ [seconds-per-round] [rounds] [configs...]
 *
 * Configurations are applied in turn, round after round (A B C A B C ...), so slow signal drift
 * affects all of them equally. For each round: apply, soft reset, measure time to lock, then for the
 * rest of the round sample every 250 ms: lock, MER (CE_EST_EVM -> dB), pre-RS BER (RSD_BER_EST),
 * TS packet errors (PER), dropouts (lock lost). Results: table on stdout, JSON lines in bench.jsonl.
 *
 * Configs:
 *   base      current driver settings (Linux rtl2832 + R820T table)
 *   f1c1/2/3  Realtek "Function 1" configuration 1/2/3 (channel-estimation / FFT registers from the
 *             Realtek 2.2.2 driver, rtl2832_func1_SetCommonReg + SetRegWithFftMode + SetRegWithConfigMode)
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
static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static int rd(int a, int msb, int lsb) { return dvb_demod_field(c, a, msb, lsb, -1); }
static void wr(int a, int msb, int lsb, int v) { dvb_demod_field(c, a, msb, lsb, v); }

/* Realtek rtl2832_func1_ResetReg: "normal" values */
static void f1_reset(void)
{
	wr(0x165, 2, 0, 0x7); wr(0x168, 5, 4, 0x3);
	wr(0x15b, 2, 0, 0x5); wr(0x15b, 5, 3, 0x5); wr(0x15c, 2, 0, 0x5); wr(0x15c, 5, 3, 0x5);
	wr(0x1d0, 3, 2, 0x0); wr(0x1d1, 14, 0, 0); wr(0x1d3, 14, 0, 0); wr(0x1d5, 14, 0, 0);
	wr(0x201, 0, 0, 0x1); wr(0x2b4, 7, 6, 0x3); wr(0x2d2, 1, 1, 0x0); wr(0x2b5, 7, 7, 0x1);
}

static void f1_config(int cfg /* 0..2 */, int fft8k)
{
	static const int R0[3] = {5, 4, 5}, R1[3] = {5, 4, 7}, R2[3] = {5, 4, 7}, R3[3] = {7, 6, 5}, R4[3] = {3, 3, 2};
	static const long R5[3] = {4437, 4437, 4325}, R6[3] = {6000, 5500, 6500}, R7[3] = {6552, 5800, 5850};
	const long bwc = 64;   /* 8 MHz */
	/* SetCommonReg */
	wr(0x165, 2, 0, 0x5); wr(0x168, 5, 4, 0x0); wr(0x2d2, 1, 1, 0x1); wr(0x2b5, 7, 7, 0x0);
	/* SetRegWithFftMode: 2K {0x0, 0x3}, 8K {0x1, 0x0} */
	wr(0x201, 0, 0, fft8k ? 1 : 0); wr(0x2b4, 7, 6, fft8k ? 0 : 3);
	/* SetRegWithConfigMode */
	wr(0x15b, 2, 0, R0[cfg]); wr(0x15b, 5, 3, R1[cfg]); wr(0x15c, 2, 0, R2[cfg]); wr(0x15c, 5, 3, R3[cfg]);
	wr(0x1d0, 3, 2, R4[cfg]);
	wr(0x1d1, 14, 0, (int)(R5[cfg] * 7 * 2048 * 8 / (1000 * bwc)));
	wr(0x1d3, 14, 0, (int)(R6[cfg] * 7 * 2048 * 8 / (1000 * bwc)));
	wr(0x1d5, 14, 0, (int)(R7[cfg] * 7 * 2048 * 8 / (1000 * bwc)));
}

static uint32_t FREQ;
/* tuner configs:  g:TENTHS (manual gain)  lm:L,M,V (LNA, mixer, VGA index)  lpf:N  hpf:N  imr:P,G  lo:HZ */
static void apply(const char *name, int fft8k)
{
	int a1, a2, a3;
	/* back to the normal state first */
	dvb_set_tuning(c, NULL);
	dvb_set_gain(c, -1);
	dvb_tune_offset(c, FREQ, 8000000, strncmp(name, "lo:", 3) ? 0 : atoi(name + 3), 3000);
	dvb_tuner_reg(c, 0x0b, 0x0b, 0xef);
	/* r:REG,MASK,VAL[+r:REG,MASK,VAL...]  any tuner register(s), hex, after tuning */
	if (!strncmp(name, "r:", 2)) {
		const char *q = name;
		while (q && !strncmp(q, "r:", 2)) {
			unsigned rg, mk, vl;
			if (sscanf(q, "r:%x,%x,%x", &rg, &mk, &vl) == 3) dvb_tuner_reg(c, (int)rg, (int)vl, (int)mk);
			q = strchr(q, '+'); if (q) q++;
		}
	}
	else if (sscanf(name, "g:%d", &a1) == 1) dvb_set_gain(c, a1);
	else if (sscanf(name, "lm:%d,%d,%d", &a1, &a2, &a3) == 3) { dvb_set_gain(c, 496); dvb_set_lna_mix(c, a1, a2); dvb_tuner_reg(c, 0x0c, a3, 0x0f); }
	else if (sscanf(name, "lpf:%d", &a1) == 1) dvb_tuner_reg(c, 0x0b, a1 << 5, 0xe0);
	else if (sscanf(name, "hpf:%d", &a1) == 1) dvb_tuner_reg(c, 0x0b, a1, 0x0f);
	else if (sscanf(name, "imr:%d,%d", &a1, &a2) == 2) { dvb_tuner_reg(c, 0x08, a1, 0x3f); dvb_tuner_reg(c, 0x09, a2, 0x3f); }
	f1_reset();
	if (!strcmp(name, "f1c1")) f1_config(0, fft8k);
	else if (!strcmp(name, "f1c2")) f1_config(1, fft8k);
	else if (!strcmp(name, "f1c3")) f1_config(2, fft8k);
	dvb_restart_acquisition(c);
}

static double mer_db(void)
{
	static const double cst[3][4] = {
		{85387325, 85387325, 85387325, 85387325},
		{86676178, 86676178, 87167949, 87795660},
		{87659938, 87659938, 87885178, 88241743}};
	int t0 = rd(0x33c, 7, 0), con = (t0 >> 2) & 3, hie = (t0 >> 4) & 7;
	int raw = rd(0x40c, 15, 0);
	if (con > 2 || hie > 3 || raw <= 0) return NAN;
	return (cst[con][hie] / 16777216.0 - log10(raw)) * 10.0;
}

typedef struct { double lock_t, lockfrac, mer, ber, per, drops; int n; } res_t;

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: dvbbench MHZ [secs] [rounds] [configs...]\n"); return 1; }
	double mhz = atof(argv[1]);
	int secs = argc > 2 ? atoi(argv[2]) : 15, rounds = argc > 3 ? atoi(argv[3]) : 4;
	const char *defcfg[] = {"base", "f1c1", "f1c2", "f1c3"};
	const char **cfg = argc > 4 ? (const char **)argv + 4 : defcfg;
	int ncfg = argc > 4 ? argc - 4 : 4;
	char err[64];
	c = dvb_open(0, -1, 0, err, sizeof err);
	if (!c) { printf("open: %s\n", err); return 1; }
	FREQ = (uint32_t)(mhz * 1e6);
	dvb_tune(c, FREQ, 8000000, 4000);
	sleep(2);
	int fft8k = (rd(0x351, 2, 2) == 1);
	printf("%.1f MHz, FFT %s, %d s x %d rounds per config. Function 1 criterion now: reg0=%d reg1=%d\n",
		mhz, fft8k ? "8K" : "2K", secs, rounds, rd(0x322, 0, 0), rd(0x31a, 15, 3));
	FILE *log = fopen("bench.jsonl", "a");
	res_t tot[64] = {{0}};
	for (int r = 0; r < rounds; r++) {
		for (int k = 0; k < ncfg; k++) {
			apply(cfg[k], fft8k);
			double t0 = now(), lt = -1;
			dvb_signal s;
			while (now() - t0 < secs * 0.5) {           /* time to lock (max half the round) */
				usleep(50000);
				if (rd(0x351, 6, 3) == 11) { lt = now() - t0; break; }
			}
			dvb_get_signal(c, &s);                       /* resets the PER window */
			int n = 0, lk = 0, drops = 0, prev = 1, nm = 0;
			double mer = 0, ber = 0;
			while (now() - t0 < secs) {
				usleep(250000);
				int l = rd(0x351, 6, 3) == 11;
				lk += l; if (prev && !l) drops++; prev = l;
				double m = mer_db(); if (!isnan(m)) { mer += m; nm++; }
				ber += rd(0x34e, 15, 0);
				n++;
			}
			dvb_get_signal(c, &s);
			res_t x = {lt < 0 ? secs * 0.5 : lt, n ? (double)lk / n : 0, nm ? mer / nm : NAN, n ? ber / n : 0, s.per, drops, 1};
			printf("round %d %-5s lock after %4.1f s  locked %3.0f%%  MER %5.1f dB  preRS-BER %6.0f  PER %5.1f%%  dropouts %.0f\n",
				r + 1, cfg[k], x.lock_t, x.lockfrac * 100, x.mer, x.ber, x.per * 100, x.drops);
			fflush(stdout);
			if (log) fprintf(log, "{\"t\":%ld,\"mhz\":%.1f,\"cfg\":\"%s\",\"round\":%d,\"lock_s\":%.2f,\"locked\":%.3f,\"mer\":%.2f,\"ber\":%.0f,\"per\":%.4f,\"drops\":%.0f}\n",
				(long)time(NULL), mhz, cfg[k], r + 1, x.lock_t, x.lockfrac, x.mer, x.ber, x.per, x.drops);
			tot[k].lock_t += x.lock_t; tot[k].lockfrac += x.lockfrac; if (!isnan(x.mer)) tot[k].mer += x.mer;
			tot[k].ber += x.ber; tot[k].per += x.per; tot[k].drops += x.drops; tot[k].n++;
		}
	}
	printf("\nSUMMARY %.1f MHz (averages over %d rounds)\n", mhz, rounds);
	printf("config  lock-time  locked   MER     preRS-BER   PER     dropouts\n");
	for (int k = 0; k < ncfg; k++) {
		res_t *t = &tot[k]; int n = t->n ? t->n : 1;
		printf("%-6s  %5.1f s   %4.0f%%  %5.1f dB  %8.0f   %5.1f%%   %.1f\n", cfg[k], t->lock_t / n, t->lockfrac / n * 100,
			t->mer / n, t->ber / n, t->per / n * 100, t->drops / n);
	}
	apply("base", fft8k);
	if (log) fclose(log);
	dvb_close(c);
	return 0;
}
