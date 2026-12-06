/* spurscan F0_MHZ F1_MHZ STEP_MHZ [gain_tenths]: averaged power spectrum (2.4 MS/s, 4096-pt FFT, ~586 Hz bins),
   central 1.6 MHz of each capture, prints narrow spurs (>= 6 dB above the local median) with absolute frequency. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <complex.h>
#include <string.h>
#include "rtl-sdr.h"
#define N 4096
static void fft(double complex *x, int n) {
	for (int i = 1, j = 0; i < n; i++) { int b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) { double complex t = x[i]; x[i] = x[j]; x[j] = t; } }
	for (int len = 2; len <= n; len <<= 1) { double complex w = cexp(-2 * M_PI * I / len);
		for (int i = 0; i < n; i += len) { double complex u = 1; for (int k = 0; k < len / 2; k++) { double complex a = x[i + k], b = x[i + k + len / 2] * u; x[i + k] = a + b; x[i + k + len / 2] = a - b; u *= w; } } }
}
static int cmp(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return x < y ? -1 : x > y; }
int main(int argc, char **argv) {
	double f0 = atof(argv[1]), f1 = atof(argv[2]), st = atof(argv[3]); int g = argc > 4 ? atoi(argv[4]) : 400;
	rtlsdr_dev_t *d; if (rtlsdr_open(&d, 0) < 0) { printf("open failed\n"); return 1; }
	rtlsdr_set_sample_rate(d, 2400000); rtlsdr_set_tuner_gain_mode(d, 1); rtlsdr_set_tuner_gain(d, g);
	static unsigned char buf[N * 2 * 64]; static double p[N]; double complex x[N]; double win[N];
	for (int i = 0; i < N; i++) win[i] = 0.5 - 0.5 * cos(2 * M_PI * i / N);
	for (double fc = f0; fc <= f1 + 1e-6; fc += st) {
		rtlsdr_set_center_freq(d, (uint32_t)(fc * 1e6)); rtlsdr_reset_buffer(d);
		int n; rtlsdr_read_sync(d, buf, sizeof buf, &n);
		memset(p, 0, sizeof p); int frames = 0;
		for (int rep = 0; rep < 12; rep++) {
			rtlsdr_read_sync(d, buf, sizeof buf, &n);
			for (int f = 0; f + N * 2 <= n; f += N * 2, frames++) {
				for (int i = 0; i < N; i++) x[i] = ((buf[f + 2 * i] - 127.4) + I * (buf[f + 2 * i + 1] - 127.4)) * win[i];
				fft(x, N);
				for (int i = 0; i < N; i++) p[i] += creal(x[i] * conj(x[i]));
			}
		}
		double db[N]; for (int i = 0; i < N; i++) { int k = (i + N / 2) % N; db[i] = 10 * log10(p[k] / frames + 1e-9); }
		double bw = 2.4e6 / N;
		if (getenv("PROFILE")) {                                      /* 100 kHz average levels */
			for (int i = N / 2 - 1365; i + 171 <= N / 2 + 1365; i += 171) {
				double a = 0; int m = 0; for (int k = i; k < i + 171; k++) if (abs(k - N / 2) >= 4) { a += pow(10, db[k] / 10); m++; }
				printf("%.2f %.1f\n", fc + (i + 85 - N / 2) * bw / 1e6, 10 * log10(a / m));
			}
			continue;
		}
		for (int i = N / 2 - 1365; i < N / 2 + 1365; i++) {          /* central 1.6 MHz */
			if (abs(i - N / 2) < 4) continue;                         /* DC */
			double loc[61]; int m = 0; for (int k = i - 30; k <= i + 30; k++) loc[m++] = db[k];
			qsort(loc, m, sizeof(double), cmp);
			double ex = db[i] - loc[30];
			if (ex >= 6 && db[i] >= db[i - 1] && db[i] >= db[i + 1])
				printf("%.4f MHz  +%.1f dB above local floor   (capture centre %.1f)\n", fc + (i - N / 2) * bw / 1e6, ex, fc);
		}
		fflush(stdout);
	}
	rtlsdr_close(d); return 0;
}
