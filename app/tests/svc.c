/* svc MHZ [ADDR VAL]...: tune, apply demod bytes, then try to read the service list (PAT/SDT) for 25 s and
   measure packets/s and PER with a service playing. Proves whether packets are really decodable. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
static void sink(const uint8_t *d, size_t n, void *u) { (void)d; (void)n; (void)u; }
int main(int argc, char **argv) {
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(atof(argv[1]) * 1e6), 8000000, 4000);
	for (int k = 2; k + 1 < argc; k += 2) dvb_demod_field(c, (int)strtol(argv[k], NULL, 16), 7, 0, (int)strtol(argv[k + 1], NULL, 16));
	dvb_restart_acquisition(c); sleep(2);
	int ns = dvb_wait_services(c, 25000);
	dvb_service sv[64]; int n = dvb_get_services(c, sv, 64);
	printf("services found: %d\n", n);
	for (int i = 0; i < n; i++) printf("  %s (sid %d)%s\n", sv[i].name, sv[i].sid, sv[i].has_video ? " video" : "");
	int sid = -1; for (int i = 0; i < n; i++) if (sv[i].has_video) { sid = sv[i].sid; break; }
	if (sid >= 0) dvb_select_service(c, sid, sink, NULL);
	dvb_signal s; dvb_get_signal(c, &s); uint64_t p0 = s.packets; sleep(10); dvb_get_signal(c, &s);
	printf("packets/s %.0f  PER %.1f%%  (ns=%d)\n", (s.packets - p0) / 10.0, s.per * 100, ns);
	dvb_close(c); return 0;
}
