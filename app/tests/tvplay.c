/* tvplay MHz gain_tenths(-1 auto) seconds [sid] : print signal, stream first TV service to stdout */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include "../Core/dvbcore.h"
static void out(const uint8_t *d, size_t n, void *u) { (void)u; if (fwrite(d, 1, n, stdout) != n) exit(0); }
int main(int argc, char **argv) {
	signal(SIGPIPE, SIG_IGN);
	double mhz = atof(argv[1]); int gain = atoi(argv[2]); int secs = atoi(argv[3]); int sid = argc > 4 ? atoi(argv[4]) : -1;
	char err[64]; dvb_ctx *c = dvb_open(0, gain, 0, err, sizeof err); if (!c) { fprintf(stderr, "open %s\n", err); return 1; }
	int l = dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 4000);
	dvb_signal s; dvb_get_signal(c, &s);
	fprintf(stderr, "%.1f MHz gain %s: lock %d, signal %d, CNR %.1f dB, %s %s %s\n", mhz, gain < 0 ? "auto" : "", l, s.has_signal, s.cnr, s.modulation, s.code_rate, s.fft);
	if (!s.has_signal) { dvb_close(c); return 2; }
	int n = dvb_wait_services(c, 8000);
	dvb_service sv[64]; n = dvb_get_services(c, sv, 64);
	for (int i = 0; i < n; i++) fprintf(stderr, "  service %d: %s (%s)%s\n", sv[i].sid, sv[i].name, sv[i].provider, sv[i].scrambled ? " scrambled" : "");
	if (sid < 0) for (int i = 0; i < n; i++) if (sv[i].has_video && !sv[i].scrambled) { sid = sv[i].sid; break; }
	if (sid >= 0) dvb_select_service(c, sid, out, NULL);
	for (int t = 0; t < secs; t++) { sleep(1); dvb_get_signal(c, &s); fprintf(stderr, "t=%2d lock %d CNR %.1f dB errors %.0f %%\n", t, s.locked, s.cnr, s.per * 100); }
	dvb_select_service(c, -1, NULL, NULL); dvb_close(c); return 0; }
