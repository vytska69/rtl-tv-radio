/* Does the FFT-mode preset help? Tune the strong 474 first (learns the mode), then the weak one. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
static void meas(dvb_ctx *c, double mhz, const char *lbl) {
	int lk = 0, n = 0; double cs = 0, ps = 0;
	for (int r = 0; r < 4; r++) {
		dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 3000);
		for (int t = 0; t < 5; t++) { sleep(1); dvb_signal s; dvb_get_signal(c, &s); lk += s.locked; if (s.has_signal) { cs += s.cnr; n++; } ps += s.per; }
	}
	printf("%.0f MHz %s: lock %d/20 s, CNR %.1f dB, errors %.0f%%\n", mhz, lbl, lk, n ? cs / n : 0, ps / 20 * 100);
	fflush(stdout);
}
int main(int argc, char **argv) {
	char err[64]; double mhz = atof(argv[1]);
	dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	meas(c, mhz, "automatic mode detection");
	dvb_tune(c, 474000000, 8000000, 3000); sleep(2);
	meas(c, mhz, "with mode preset from 474");
	dvb_close(c); return 0; }
