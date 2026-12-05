/* capture MHZ SECS FILE: measure, then dump the raw TS (all packets, also damaged ones) */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
int main(int argc, char **argv) {
	char err[64]; double mhz = atof(argv[1]); int secs = argc > 2 ? atoi(argv[2]) : 0;
	int gain = getenv("GAIN") ? atoi(getenv("GAIN")) : -1; dvb_ctx *c = dvb_open(0, gain, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 4000);
	dvb_signal s; double cnr = 0, per = 0; int lk = 0, n = 0;
	dvb_get_signal(c, &s);
	if (secs > 0 && argc > 3) dvb_raw_dump(c, argv[3]);
	int T = secs > 0 ? secs : 8;
	for (int t = 0; t < T; t++) { sleep(1); dvb_get_signal(c, &s); cnr += s.cnr; per += s.per; lk += s.locked; n++; }
	dvb_raw_dump(c, NULL);
	printf("%.0f MHz: locked %d/%d s, MER %.1f dB, PER %.0f%%, %s %s GI %s %s\n", mhz, lk, n, cnr / n, per / n * 100, s.modulation, s.code_rate, s.guard, s.fft);
	dvb_close(c); return 0; }
