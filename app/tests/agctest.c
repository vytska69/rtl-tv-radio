#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
int main(void) {
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	double fr[] = {474, 482, 522, 570, 610, 658, 700, 770, 802};
	printf("MHz    IF_AGC  RF_AGC  stage  CNR\n");
	for (int i = 0; i < 9; i++) {
		dvb_tune(c, (uint32_t)(fr[i] * 1e6), 8000000, 1500);
		usleep(800000);
		int ifa = dvb_demod_field(c, 0x359, 13, 0, -1), rfa = dvb_demod_field(c, 0x35b, 13, 0, -1), st = dvb_demod_field(c, 0x351, 6, 3, -1);
		if (ifa & 0x2000) ifa -= 0x4000; if (rfa & 0x2000) rfa -= 0x4000;
		dvb_signal s; dvb_get_signal(c, &s);
		printf("%5.0f  %6d  %6d  %5d  %4.1f\n", fr[i], ifa, rfa, st, s.cnr);
	}
	dvb_close(c); return 0; }
