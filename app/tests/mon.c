#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
/* mon MHz gain secs: lock / CNR / errors once a second */
int main(int argc, char **argv) {
	char err[64]; double mhz = atof(argv[1]); int gain = atoi(argv[2]), secs = atoi(argv[3]);
	dvb_ctx *c = dvb_open(0, gain, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 3000);
	double cs = 0; int n = 0, lk = 0; double ps = 0;
	for (int t = 0; t < secs; t++) {
		sleep(1); dvb_signal s; dvb_get_signal(c, &s);
		if (s.has_signal) { cs += s.cnr; n++; } lk += s.locked; ps += s.per;
	}
	printf("%.1f MHz gain %s: signal %d/%d s, lock %d/%d s, avg CNR %.1f dB, avg errors %.0f%%\n", mhz, gain < 0 ? "auto" : argv[2], n, secs, lk, secs, n ? cs / n : 0, ps / secs * 100);
	dvb_close(c); return 0; }
