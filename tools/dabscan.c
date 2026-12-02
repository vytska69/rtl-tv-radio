/* dabscan - look for DAB ensembles in band III with an RTL-SDR (spectrum shape + null symbol period) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <complex.h>
#include "rtl-sdr.h"

#define FS 2048000
#define N 2048

static const struct { const char *n; double f; } ch[] = {
 {"5A",174.928},{"5B",176.640},{"5C",178.352},{"5D",180.064},{"6A",181.936},{"6B",183.648},{"6C",185.360},{"6D",187.072},
 {"7A",188.928},{"7B",190.640},{"7C",192.352},{"7D",194.064},{"8A",195.936},{"8B",197.648},{"8C",199.360},{"8D",201.072},
 {"9A",202.928},{"9B",204.640},{"9C",206.352},{"9D",208.064},{"10A",209.936},{"10N",210.096},{"10B",211.648},{"10C",213.360},{"10D",215.072},
 {"11A",216.928},{"11N",217.088},{"11B",218.640},{"11C",220.352},{"11D",222.064},{"12A",223.936},{"12N",224.096},{"12B",225.648},{"12C",227.360},{"12D",229.072},
 {"13A",230.784},{"13B",232.496},{"13C",234.208},{"13D",235.776},{"13E",237.488},{"13F",239.200}};

static void fft(double complex *x, int n)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) { double complex t = x[i]; x[i] = x[j]; x[j] = t; }
	}
	for (int len = 2; len <= n; len <<= 1) {
		double complex w = cexp(-2 * M_PI * I / len);
		for (int i = 0; i < n; i += len) {
			double complex u = 1;
			for (int k = 0; k < len / 2; k++) {
				double complex a = x[i + k], b = x[i + k + len / 2] * u;
				x[i + k] = a + b; x[i + k + len / 2] = a - b;
				u *= w;
			}
		}
	}
}

int main(void)
{
	rtlsdr_dev_t *d;
	if (rtlsdr_open(&d, 0) < 0) { fprintf(stderr, "open failed\n"); return 1; }
	rtlsdr_set_sample_rate(d, FS);
	rtlsdr_set_tuner_gain_mode(d, 1);
	rtlsdr_set_tuner_gain(d, 402);
	int len = FS / 2 * 2; /* 0.5 s of IQ bytes */
	unsigned char *buf = malloc(len * 2 + 16384);
	double *psd = malloc(sizeof(double) * N);
	double complex *x = malloc(sizeof(double complex) * N);
	printf("chan   MHz      in/out dB  null-dip dB  verdict\n");
	for (size_t c = 0; c < sizeof ch / sizeof ch[0]; c++) {
		rtlsdr_set_center_freq(d, (uint32_t)(ch[c].f * 1e6 + 0.5));
		rtlsdr_reset_buffer(d);
		int n_read;
		rtlsdr_read_sync(d, buf, 262144, &n_read); /* settle */
		int total = 0;
		while (total < len * 2) {
			if (rtlsdr_read_sync(d, buf + total, 262144, &n_read) < 0) break;
			total += n_read;
		}
		int ns = total / 2;
		/* averaged spectrum */
		memset(psd, 0, sizeof(double) * N);
		int nf = 0;
		for (int o = 0; o + N <= ns; o += N) {
			for (int i = 0; i < N; i++) {
				double w = 0.5 - 0.5 * cos(2 * M_PI * i / N);
				x[i] = w * ((buf[2 * (o + i)] - 127.5) + I * (buf[2 * (o + i) + 1] - 127.5));
			}
			fft(x, N);
			for (int i = 0; i < N; i++) psd[i] += creal(x[i] * conj(x[i]));
			nf++;
		}
		double in = 0, out = 0; int nin = 0, nout = 0;
		for (int i = 0; i < N; i++) {
			int k = i < N / 2 ? i : i - N; /* 1 kHz per bin */
			int a = abs(k);
			if (a > 20 && a < 700) { in += psd[i]; nin++; }
			else if (a > 850 && a < 980) { out += psd[i]; nout++; }
		}
		double ratio = 10 * log10((in / nin) / (out / nout));
		/* null symbol: fold power with 96 ms period in 0.25 ms bins */
		int period = (int)(0.096 * FS), bin = 512, nb = period / bin;
		double fold[400] = {0}; int cnt[400] = {0};
		for (int i = 0; i < ns; i++) {
			double I_ = buf[2 * i] - 127.5, Q = buf[2 * i + 1] - 127.5;
			int b = (i % period) / bin;
			if (b < nb) { fold[b] += I_ * I_ + Q * Q; cnt[b]++; }
		}
		double mn = 1e300, sum = 0;
		for (int b = 0; b < nb; b++) { fold[b] /= cnt[b] ? cnt[b] : 1; sum += fold[b]; if (fold[b] < mn) mn = fold[b]; }
		double dip = 10 * log10((sum / nb) / mn);
		const char *v = (ratio > 6 && dip > 2) ? "DAB!" : (ratio > 6 ? "signal (not DAB?)" : "-");
		printf("%-5s %8.3f   %6.1f      %6.1f      %s\n", ch[c].n, ch[c].f, ratio, dip, v);
		if (ratio > 5) {
			double ref = out / nout;
			printf("      profile (100 kHz steps, dB over noise, -1000..+1000 kHz):\n      ");
			for (int seg = -10; seg < 10; seg++) {
				double p = 0; int k2 = 0;
				for (int k = seg * 100; k < seg * 100 + 100; k++) { if (abs(k) < 15) continue; int i = k < 0 ? k + N : k; p += psd[i]; k2++; }
				printf("%4.0f", 10 * log10(p / k2 / ref));
			}
			/* strongest narrow peak */
			int pk = 0; double pv = 0;
			for (int i = 0; i < N; i++) { int k = i < N/2 ? i : i - N; if (abs(k) > 15 && psd[i] > pv) { pv = psd[i]; pk = k; } }
			printf("\n      strongest bin: %+d kHz, %.1f dB over noise\n", pk, 10 * log10(pv / ref));
		}
		fflush(stdout);
	}
	rtlsdr_close(d);
	return 0;
}
