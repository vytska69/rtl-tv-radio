/* thresh MHZ [secs] [rounds] VAL...: RSD_BER_FAIL_VAL (demod 0x18f, 16 bit; Linux default 0x2800) vs real TS flow.
   Per value: lock share (FSM polled every 20 ms), dropouts, packets per second, packet error ratio. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>
#include "../Core/dvbcore.h"
static void sink(const uint8_t *d, size_t n, void *u) { (void)d; (void)n; (void)u; }
static double now(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
int main(int argc, char **argv)
{
	double mhz = atof(argv[1]); int secs = atoi(argv[2]), rounds = atoi(argv[3]);
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err);
	if (!c) { printf("open: %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 4000);
	sleep(2);
	dvb_demod_field(c, 0x18f, 15, 0, 0xffff);       /* keep the lock while the service list is read */
	int ns = dvb_wait_services(c, 15000);
	dvb_service sv[64]; int nsv = dvb_get_services(c, sv, 64);
	int sid = -1; for (int i = 0; i < nsv; i++) if (sv[i].has_video) { sid = sv[i].sid; printf("service: %s\n", sv[i].name); break; }
	if (sid < 0 && nsv > 0) sid = sv[0].sid;
	printf("services %d, playing sid %d\n", ns, sid);
	if (sid >= 0) dvb_select_service(c, sid, sink, NULL);
	dvb_demod_field(c, 0x18f, 15, 0, 0x2800);
	printf("%.1f MHz, default 0x18f = %04x\n", mhz, dvb_demod_field(c, 0x18f, 15, 0, -1));
	for (int r = 0; r < rounds; r++)
		for (int k = 4; k < argc; k++) {
			int v = (int)strtol(argv[k], NULL, 16);
			dvb_demod_field(c, 0x18f, 15, 0, v);
			dvb_restart_acquisition(c);
			usleep(1500000);
			dvb_signal s; dvb_get_signal(c, &s);
			uint64_t p0 = s.packets;
			int n = 0, lk = 0, drops = 0, prev = 1; double t0 = now(), perw = 0; int np = 0;
			while (now() - t0 < secs) {
				usleep(20000);
				int l = dvb_demod_field(c, 0x351, 6, 3, -1) == 11;
				lk += l; if (prev && !l) drops++; prev = l; n++;
				if (n % 50 == 0) { dvb_get_signal(c, &s); perw += s.per; np++; }
			}
			dvb_get_signal(c, &s);
			double dt = now() - t0;
			printf("round %d 0x%04x  locked %5.1f%%  dropouts %3d  packets/s %6.0f  PER %5.2f%%\n", r + 1, v,
				100.0 * lk / n, drops, (s.packets - p0) / dt, np ? 100 * perw / np : 0);
			fflush(stdout);
		}
	dvb_close(c);
	return 0;
}
