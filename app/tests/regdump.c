/* regdump MHZ OUT: tune, play a service, dump all demodulator registers 0x000..0x4ff ("aaa: vv"). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/dvbcore.h"
static void sink(const uint8_t *d, size_t n, void *u) { (void)d; (void)n; (void)u; }
int main(int argc, char **argv) {
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(atof(argv[1]) * 1e6), 8000000, 4000);
	dvb_wait_services(c, 8000);
	dvb_service sv[32]; int n = dvb_get_services(c, sv, 32);
	for (int i = 0; i < n; i++) if (sv[i].has_video) { dvb_select_service(c, sv[i].sid, sink, NULL); break; }
	sleep(2);
	FILE *f = fopen(argv[2], "w");
	for (int a = 0; a < 0x500; a++) fprintf(f, "%03x: %02x\n", a, dvb_demod_field(c, a, 7, 0, -1) & 0xff);
	fclose(f); dvb_close(c); return 0;
}
