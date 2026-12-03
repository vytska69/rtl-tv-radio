/* Offline test of the FM channel equalizer (EQ/CMA) and multipath indicator: synthesize a 1 kHz FM tone
   (75 kHz deviation) at 240 kS/s, add an echo, demodulate with the real WFM chain, measure distortion. */
#include "../Core/sdrcore.c"

static double run(double echo_amp, int echo_delay, int eq, double *mp_out, double noise_db)
{
	sdr_ctx *c = calloc(1, sizeof *c);
	pthread_mutex_init(&c->lk, NULL); pthread_mutex_init(&c->a_lk, NULL);
	c->aud = calloc(AUD_FRAMES * 2, sizeof(float));
	c->mode = SDR_WFM; c->bw = 200000; c->freq = 100000000; c->deemph_us = 0; c->stereo_on = 0;
	c->adaptive_fm = 0; c->snr_db = 40; c->eq_on = eq;
	configure(c);
	wfm_set_bw(c, 236000);
	int N = FS2 * 3, D = echo_delay;
	cf *s = malloc(sizeof(cf) * N);
	double ph = 0;
	unsigned rs = 1;
	for (int n = 0; n < N; n++) {
		double m = sin(2 * M_PI * 1000.0 * n / FS2);
		ph += 2 * M_PI * 75000.0 * m / FS2;
		s[n] = (float)cos(ph) + (float)sin(ph) * I;
	}
	double na = pow(10, -noise_db / 20);
	for (int n = 0; n < N; n++) {
		cf x = s[n] + (n >= D ? (float)echo_amp * s[n - D] * (cosf(1.1f) + sinf(1.1f) * I) : 0);
		rs = rs * 1103515245 + 12345; float u1 = (rs >> 8) / 16777216.0f + 1e-7f;
		rs = rs * 1103515245 + 12345; float u2 = (rs >> 8) / 16777216.0f;
		float g = sqrtf(-2 * logf(u1)) * (float)na * 0.7071f;
		x += g * cosf(2 * (float)M_PI * u2) + g * sinf(2 * (float)M_PI * u2) * I;
		demod_wfm(c, x);
	}
	/* last second of audio (48 kHz): fit 1 kHz sine, residual = distortion + noise */
	int M = AR, start = c->a_fill - M;
	double sc = 0, ss = 0, tot = 0;
	for (int i = 0; i < M; i++) { double v = c->aud[(start + i) * 2]; double t = 2 * M_PI * 1000.0 * i / AR; sc += v * cos(t); ss += v * sin(t); }
	sc *= 2.0 / M; ss *= 2.0 / M;
	for (int i = 0; i < M; i++) { double v = c->aud[(start + i) * 2], t = 2 * M_PI * 1000.0 * i / AR; double r = v - sc * cos(t) - ss * sin(t); tot += r * r; }
	double sig = (sc * sc + ss * ss) / 2, res = tot / M;
	*mp_out = c->mp * 200;
	if (eq) fprintf(stderr, "   [ratio eq/plain noise above 70k: %.2f, active %d]\n", c->cma_jout / (c->cma_jin + 1e-30), c->cma_active);
	return 10 * log10(sig / (res + 1e-20));
}

int main(int argc, char **argv)
{
	if (argc > 1) cma_mu = (float)atof(argv[1]);
	double amps[] = {0, 0.3, 0.6, 0.8};
	int delays[] = {3, 8};
	printf("echo        delay   multipath   SINAD plain   SINAD with EQ\n");
	for (int a = 0; a < 4; a++) for (int d = 0; d < 2; d++) {
		if (a == 0 && d == 1) continue;
		double mp1, mp2;
		double p = run(amps[a], delays[d], 0, &mp1, 30), e = run(amps[a], delays[d], 1, &mp2, 30);
		printf("%4.0f %%   %5.1f us    %5.1f %%     %6.1f dB      %6.1f dB\n", amps[a] * 100, delays[d] * 1e6 / FS2, mp1, p, e);
	}
	return 0;
}
