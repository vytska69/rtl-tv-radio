#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
static void measure(dvb_ctx *c, const char *label, double *cnr_o, double *per_o) {
	dvb_signal s; double cnr = 0, per = 0; int n = 0;
	usleep(1200000); dvb_get_signal(c, &s);
	for (int k = 0; k < 4; k++) { usleep(400000); dvb_get_signal(c, &s); if (s.has_signal) { cnr += s.cnr; n++; } per += s.per; }
	*cnr_o = n ? cnr / n : 0; *per_o = per / 4 * 100;
	printf("%-14s CNR %5.1f dB  errors %3.0f %%\n", label, *cnr_o, *per_o); fflush(stdout);
}
int main(int argc, char **argv) {
	double mhz = atof(argv[1]);
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) return 1;
	dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 4000);
	double cnr, per, best = -1, bper = 100; int bl = -1, bm = -1;
	measure(c, "auto", &cnr, &per);
	for (int lna = 15; lna >= 7; lna -= 2)
		for (int mix = 15; mix >= 5; mix -= 2) {
			char lab[32]; snprintf(lab, sizeof lab, "LNA %2d MIX %2d", lna, mix);
			dvb_set_lna_mix(c, lna, mix);
			measure(c, lab, &cnr, &per);
			if (cnr > best) { best = cnr; bper = per; bl = lna; bm = mix; }
		}
	dvb_set_gain(c, -1);
	measure(c, "auto (again)", &cnr, &per);
	printf("BEST: LNA %d MIX %d  CNR %.1f dB errors %.0f %%\n", bl, bm, best, bper);
	dvb_close(c); return 0; }
