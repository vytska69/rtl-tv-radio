#include <stdio.h>
#include <stdlib.h>
#include "../Core/dvbcore.h"
static void prog(void *u, int p) { (void)u; static int last = -10; if (p >= last + 10) { printf("  %d %%\n", p); fflush(stdout); last = p; } }
int main(int argc, char **argv) {
	char err[64]; uint32_t f = (uint32_t)(atof(argv[1]) * 1e6);
	int gain = argc > 2 ? atoi(argv[2]) : 496;
	dvb_ctx *c = dvb_open(0, gain, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tuning t; int r = dvb_boost(c, f, 8000000, &t, NULL, prog, NULL);
	printf("result %d: before CNR %.1f dB errors %.0f %%  ->  after CNR %.1f dB errors %.0f %%\n", r, t.cnr_before, t.per_before * 100, t.cnr_after, t.per_after * 100);
	printf("lna %d mix %d vga %d lo %d lpf %d filtcal %d hpf %d filtgain %d imr %d/%d dagc %d trk %d/%d cr %d\n",
		t.lna, t.mix, t.vga, t.lo, t.lpf, t.filtcal, t.hpf, t.filtgain, t.imrph, t.imrgn, t.dagc, t.trkp, t.trki, t.crthd);
	dvb_close(c); return 0; }
