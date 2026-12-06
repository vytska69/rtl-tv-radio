/* regsweep MHZ SECS ADDR...: per demod byte, try values orig+-1, +-2, +-8 and measure real packet error ratio
   (all TS packets, TEI/CC) and MER, against a baseline taken right before each byte. Prints improvements. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <math.h>
#include <sys/time.h>
#include "../Core/dvbcore.h"
static dvb_ctx *c; static uint32_t F;
static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static double mer(void) { int raw = dvb_demod_field(c, 0x40c, 15, 0, -1); return raw > 0 ? (88241743 / 16777216.0 - log10(raw)) * 10 : NAN; }
static double good_last;
static void meas(int secs, double *per, double *m, double *lk) {
	dvb_restart_acquisition(c); usleep(1200000);
	dvb_signal s; dvb_get_signal(c, &s); uint64_t pk0 = s.packets;
	double t0 = now(), ms = 0; int n = 0, nl = 0, nm = 0;
	while (now() - t0 < secs) { usleep(100000); int l = dvb_demod_field(c, 0x351, 6, 3, -1) == 11; nl += l; n++; double x = mer(); if (l && !isnan(x)) { ms += x; nm++; } }
	dvb_get_signal(c, &s); good_last = (s.packets - pk0) / (now() - t0) * (1 - s.per); *per = s.per * 100; *m = nm ? ms / nm : NAN; *lk = 100.0 * nl / n;
}
int main(int argc, char **argv) {
	char err[64]; F = (uint32_t)(atof(argv[1]) * 1e6); int secs = atoi(argv[2]);
	c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, F, 8000000, 4000); sleep(2);
	FILE *log = fopen("regsweep.log", "a");
	static const int dv[6] = {1, -1, 2, -2, 8, -8};
	double t0 = now();
	for (int k = 3; k < argc; k++) {
		int a = (int)strtol(argv[k], NULL, 0), o = dvb_demod_field(c, a, 7, 0, -1);
		double bp, bm, bl; meas(secs, &bp, &bm, &bl); double bg = good_last;
		for (int j = 0; j < 6; j++) {
			int v = (o + dv[j]) & 0xff;
			dvb_demod_field(c, a, 7, 0, v);
			double p, m, l; meas(secs, &p, &m, &l); double g = good_last;
			dvb_demod_field(c, a, 7, 0, o);
			if (log) { fprintf(log, "0x%03x %02x->%02x base PER %.2f MER %.2f lock %.0f good %.0f | PER %.2f MER %.2f lock %.0f good %.0f\n", a, o, v, bp, bm, bl, bg, p, m, l, g); fflush(log); }
			if (l > 50 && g > bg * 2 + 10) { printf("  CANDIDATE 0x%03x %02x->%02x: good pkt/s %.0f -> %.0f, PER %.2f%% -> %.2f%%, MER %.2f -> %.2f\n", a, o, v, bg, g, bp, p, bm, m); fflush(stdout); }
			if (l < 5) { dvb_close(c); c = dvb_open(0, -1, 0, err, sizeof err); if (!c) return 1; dvb_tune(c, F, 8000000, 4000); sleep(2); }
		}
		double el = now() - t0;
		printf("[%d/%d] 0x%03x done, %.0f min, ~%.0f min left\n", k - 2, argc - 3, a, el / 60, el / (k - 2) * (argc - 1 - k) / 60); fflush(stdout);
	}
	dvb_close(c); return 0;
}
