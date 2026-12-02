#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
int main(int argc, char **argv) {
	char err[64]; double mhz = atof(argv[1]);
	int gains[] = {-1, 496, 531, 566, 601, 636};
	for (int i = 0; i < 6; i++) {
		dvb_ctx *c = dvb_open(0, gains[i], 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
		int l = dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 3000);
		dvb_signal s; double cnr = 0, per = 0; int n = 0, locked = 0;
		dvb_get_signal(c, &s);
		for (int k = 0; k < 8; k++) { usleep(500000); dvb_get_signal(c, &s); if (s.has_signal) { cnr += s.cnr; n++; } per += s.per; locked += s.locked; }
		printf("gain %5s: lock %d/8  CNR %.1f dB  packet errors %.0f %%\n", gains[i] < 0 ? "auto" : (char[8]){0}, locked, n ? cnr / n : 0, per / 8 * 100);
		if (gains[i] >= 0) printf("        (%.1f dB)\n", gains[i] / 10.0);
		(void)l;
		dvb_close(c);
	}
	return 0; }
