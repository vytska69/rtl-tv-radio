/* amplay - AM (MW/LW/SW) receiver for RTL-SDR (Blog V4 upconverter): writes 48 kHz s16 mono to stdout */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <complex.h>
#include <signal.h>
#include "rtl-sdr.h"

#define FS 1920000
#define OFF 60000
static volatile int stop;
static void onsig(int s) { (void)s; stop = 1; }

int main(int argc, char **argv)
{
	double khz = argc > 1 ? atof(argv[1]) : 1413;
	int seconds = argc > 2 ? atoi(argv[2]) : 60;
	double bw = argc > 3 ? atof(argv[3]) : 4500;
	double notch = argc > 4 ? atof(argv[4]) : 0;
	/* biquad notch (RBJ) at 'notch' Hz, Q 8 */
	double nb0 = 1, nb1 = 0, nb2 = 0, na1 = 0, na2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
	if (notch > 0) {
		double w0 = 2 * M_PI * notch / 48000, al = sin(w0) / (2 * 8), a0 = 1 + al;
		nb0 = 1 / a0; nb1 = -2 * cos(w0) / a0; nb2 = 1 / a0; na1 = -2 * cos(w0) / a0; na2 = (1 - al) / a0;
	}
	signal(SIGINT, onsig); signal(SIGTERM, onsig); signal(SIGPIPE, onsig);
	rtlsdr_dev_t *d;
	if (rtlsdr_open(&d, 0) < 0) { fprintf(stderr, "open failed\n"); return 1; }
	rtlsdr_set_sample_rate(d, FS);
	rtlsdr_set_tuner_gain_mode(d, 0);
	uint32_t f = (uint32_t)(khz * 1000) - OFF;
	rtlsdr_set_center_freq(d, f);
	rtlsdr_reset_buffer(d);

	/* stage 2 FIR: 240 kHz -> 48 kHz, cutoff bw */
	enum { NT = 255 };
	double h[NT];
	double fc = bw / 240000.0;
	for (int i = 0; i < NT; i++) {
		int m = i - NT / 2;
		double s = m == 0 ? 2 * fc : sin(2 * M_PI * fc * m) / (M_PI * m);
		h[i] = s * (0.42 - 0.5 * cos(2 * M_PI * i / (NT - 1)) + 0.08 * cos(4 * M_PI * i / (NT - 1)));
	}
	double complex hist[NT] = {0};
	int hp = 0, dec5 = 0;
	double complex acc = 0; int dec8 = 0;
	double complex rot = 1, step = cexp(-2 * M_PI * I * OFF / FS);
	double carrier = 0, dc = 0, peak = 0;
	unsigned char buf[262144];
	short out[16384];
	long long frames = 0, total_frames = (long long)seconds * 48000;
	double sp_c = 0, sp_n = 0; int sp_cnt = 0;
	int nread;
	rtlsdr_read_sync(d, buf, sizeof buf, &nread);
	while (!stop && frames < total_frames) {
		if (rtlsdr_read_sync(d, buf, sizeof buf, &nread) < 0) break;
		int no = 0;
		for (int i = 0; i + 1 < nread; i += 2) {
			double complex z = ((buf[i] - 127.5) + I * (buf[i + 1] - 127.5)) * rot;
			rot *= step;
			acc += z;
			if (++dec8 < 8) continue;
			dec8 = 0;
			hist[hp] = acc / 8; acc = 0;
			hp = (hp + 1) % NT;
			if (++dec5 < 5) continue;
			dec5 = 0;
			double complex y = 0;
			for (int k = 0; k < NT; k++) y += h[k] * hist[(hp + k) % NT];
			double env = cabs(y);
			carrier += (env - carrier) * 0.0005;
			dc += (env - dc) * 0.002;
			double a = carrier > 1e-9 ? (env - dc) / carrier : 0;
			double xn = a;
			a = nb0 * xn + nb1 * x1 + nb2 * x2 - na1 * y1 - na2 * y2;
			x2 = x1; x1 = xn; y2 = y1; y1 = a;
			double s = a * 0.5 * 32767;
			if (fabs(s) > peak) peak = fabs(s);
			if (s > 32767) s = 32767; if (s < -32767) s = -32767;
			out[no++] = (short)s;
			frames++;
		}
		if ((rot = rot / cabs(rot)), 0) {}
		/* rough stats: carrier vs wideband level */
		if (no && fwrite(out, 2, no, stdout) != (size_t)no) break;
		if (frames / 48000 != (frames - no) / 48000) {
			fprintf(stderr, "t=%llds carrier level %.1f dB\n", frames / 48000, 20 * log10(carrier + 1e-9));
		}
	}
	rtlsdr_close(d);
	(void)sp_c; (void)sp_n; (void)sp_cnt; (void)peak;
	return 0;
}
