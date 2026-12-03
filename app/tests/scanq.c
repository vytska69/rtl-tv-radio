/* quick UHF measurement: per channel lock / signal / CNR / errors, with and without the FFT-mode preset */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
int main(int argc, char **argv) {
	char err[64]; int gain = argc > 1 ? atoi(argv[1]) : -1;
	dvb_ctx *c = dvb_open(0, gain, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	printf("ch  MHz    lock sig  CNR dB  errors  services\n");
	for (int ch = 21; ch <= 69; ch++) {
		uint32_t f = 474000000u + (ch - 21) * 8000000u;
		int l = dvb_tune(c, f, 8000000, 2500);
		dvb_signal s; dvb_get_signal(c, &s); usleep(1500000); dvb_get_signal(c, &s);
		int n = 0;
		if (l) { dvb_wait_services(c, 6000); dvb_service sv[64]; n = dvb_get_services(c, sv, 64); }
		if (s.has_signal || l) printf("%2d  %5.1f  %4d %3d  %6.1f  %5.0f%%  %d  %s %s GI %s\n", ch, f / 1e6, s.locked, s.has_signal, s.cnr, s.per * 100, n, s.modulation, s.code_rate, s.guard);
		fflush(stdout);
	}
	dvb_close(c); return 0; }
