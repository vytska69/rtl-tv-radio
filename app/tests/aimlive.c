/* aimlive MHZ [SECS]: live antenna aiming by voice. Every window: good TS packets per second and MER, spoken
   with the system voice ("say"). Good packets show multipath notches that the average signal level hides. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <math.h>
#include <sys/time.h>
#include "../Core/dvbcore.h"
static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
int main(int argc, char **argv) {
	double mhz = atof(argv[1]); double win = argc > 2 ? atof(argv[2]) : 2.0;
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 4000);
	system("espeak-ng -v lt+max -s 260 'Taikymas pradėtas'");
	int lost = 0;
	for (;;) {
		dvb_signal s; dvb_get_signal(c, &s); uint64_t p0 = s.packets;
		double t0 = now(), ms = 0; int nm = 0, nl = 0, n = 0;
		while (now() - t0 < win) { usleep(100000); int l = dvb_demod_field(c, 0x351, 6, 3, -1) == 11; nl += l; n++;
			int raw = dvb_demod_field(c, 0x40c, 15, 0, -1); if (l && raw > 0) { ms += (88241743 / 16777216.0 - log10(raw)) * 10; nm++; } }
		dvb_get_signal(c, &s);
		double good = (s.packets - p0) / (now() - t0) * (1 - s.per);
		char cmd[160];
		if (nl == 0) { if (++lost % 2 == 1) system("espeak-ng -v lt+max -s 260 'nėra signalo'"); dvb_restart_acquisition(c); continue; }
		lost = 0;
		double mer = nm ? ms / nm : 0;
		printf("%.0f good pkt/s  MER %.1f dB  PER %.1f%%\n", good, mer, s.per * 100); fflush(stdout);
		snprintf(cmd, sizeof cmd, "espeak-ng -v lt+max -s 260 '%.0f, %d kablelis %d'", good, (int)mer, (int)(fmod(mer, 1) * 10));
		system(cmd);
	}
}
