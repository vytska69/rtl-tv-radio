/* gpiotest MHZ SECS ROUNDS: V4 board controls at UHF - R828D open-drain notch (0x17 bit 3) and RTL2832U GPIO 1-7
   (GPIO 0 = bias tee is never touched). Measures lock, MER, PER and good packets/s; restores GPIO registers after each. */
#include "../Core/dvbcore.c"
#include <sys/time.h>
uint16_t rtlsdr_read_reg(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint8_t len);
int rtlsdr_write_reg(rtlsdr_dev_t *dev, uint8_t block, uint16_t addr, uint16_t val, uint8_t len);
static double now2(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec + t.tv_usec / 1e6; }
static void sink(const uint8_t *d, size_t n, void *u) { (void)d; (void)n; (void)u; }
#define GPO 0x3001
#define GPOE 0x3003
#define GPD 0x3004
int main(int argc, char **argv) {
	double mhz = atof(argv[1]); int secs = atoi(argv[2]), rounds = atoi(argv[3]);
	char err[64]; dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err); if (!c) { printf("open %s\n", err); return 1; }
	dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 4000); sleep(2);
	uint16_t o_gpo = rtlsdr_read_reg(c->dev, 2, GPO, 1), o_gpoe = rtlsdr_read_reg(c->dev, 2, GPOE, 1), o_gpd = rtlsdr_read_reg(c->dev, 2, GPD, 1);
	int o17 = dvb_tuner_reg(c, 0x17, -1, 0);
	printf("GPO %02x GPOE %02x GPD %02x  tuner 0x17 %02x\n", o_gpo, o_gpoe, o_gpd, o17);
	const char *names[20]; int n = 0; names[n++] = "base"; names[n++] = "notch-off"; names[n++] = "notch-on";
	static char buf[20][16];
	for (int g = 1; g <= 7; g++) for (int v = 0; v <= 1; v++) { snprintf(buf[n], 16, "gpio%d=%d", g, v); names[n] = buf[n]; n++; }
	names[n++] = "base";
	for (int r = 0; r < rounds; r++)
		for (int k = 0; k < n; k++) {
			const char *nm = names[k];
			if (!strcmp(nm, "notch-off")) dvb_tuner_reg(c, 0x17, 0x00, 0x08);
			else if (!strcmp(nm, "notch-on")) dvb_tuner_reg(c, 0x17, 0x08, 0x08);
			else if (!strncmp(nm, "gpio", 4)) {
				int g = nm[4] - '0', v = nm[6] - '0', m = 1 << g;
				rtlsdr_write_reg(c->dev, 2, GPD, o_gpd & ~m, 1);
				rtlsdr_write_reg(c->dev, 2, GPOE, o_gpoe | m, 1);
				rtlsdr_write_reg(c->dev, 2, GPO, v ? (o_gpo | m) : (o_gpo & ~m), 1);
			}
			dvb_restart_acquisition(c); usleep(1500000);
			dvb_signal s; dvb_get_signal(c, &s); uint64_t p0 = s.packets; double t0 = now2(), ms = 0; int nl = 0, nn = 0, nm2 = 0;
			while (now2() - t0 < secs) { usleep(100000); int l = dvb_demod_field(c, 0x351, 6, 3, -1) == 11; nl += l; nn++;
				int raw = dvb_demod_field(c, 0x40c, 15, 0, -1); if (l && raw > 0) { ms += (88241743 / 16777216.0 - log10(raw)) * 10; nm2++; } }
			dvb_get_signal(c, &s); double dt = now2() - t0;
			printf("round %d %-10s lock %3.0f%%  MER %5.2f  PER %6.2f%%  good pkt/s %5.0f\n", r + 1, nm, 100.0 * nl / nn, nm2 ? ms / nm2 : NAN, s.per * 100, (s.packets - p0) / dt * (1 - s.per));
			fflush(stdout);
			/* restore */
			rtlsdr_write_reg(c->dev, 2, GPO, o_gpo, 1); rtlsdr_write_reg(c->dev, 2, GPOE, o_gpoe, 1); rtlsdr_write_reg(c->dev, 2, GPD, o_gpd, 1);
			dvb_tuner_reg(c, 0x17, o17, 0xff);
		}
	dvb_close(c); return 0;
}
