/* Offline test of noise reduction on WFM: synthesize an FM broadcast (mono program: 1 kHz tone for 2 s,
   then 2 s of silence), add white noise at a given carrier-to-noise ratio, demodulate with the real chain.
   Reports SINAD of the tone and the hiss level in the silent part (relative to the tone), NR off vs on. */
#include "../Core/sdrcore.c"

static void run(double cnr_db, int nr, int stereo, double *sinad, double *hiss)
{
	sdr_ctx *c = calloc(1, sizeof *c);
	pthread_mutex_init(&c->lk, NULL); pthread_mutex_init(&c->a_lk, NULL);
	c->aud = calloc(AUD_FRAMES * 2, sizeof(float)); c->tap_fd = -1;
	c->mode = SDR_WFM; c->bw = 200000; c->freq = 100000000; c->deemph_us = 50; c->stereo_on = stereo;
	c->adaptive_fm = 0; c->snr_db = 40; c->nr_level = nr;
	configure(c);
	wfm_set_bw(c, 236000);
	int N = FS2 * 6;
	static float aout[8 * AR]; int na_out = 0;
	double ph = 0, pp = 0; unsigned rs = 7;
	double na = pow(10, -cnr_db / 20) * sqrt(236000.0 / FS2);   /* noise power in 236 kHz = 1/CNR */
	for (int n = 0; n < N; n++) {
		double t = (double)n / FS2;
		double a = (t < 4 || (t >= 4 && t < 4)) ? 0 : 0;
		double prog = (fmod(t, 4) < 2) ? 0.6 * sin(2 * M_PI * 1000.0 * t) : 0;
		pp += 2 * M_PI * 19000.0 / FS2;
		double mpx = prog + (stereo ? 0.1 * sin(pp) : 0);
		ph += 2 * M_PI * 75000.0 * mpx / FS2;
		(void)a;
		cf x = (float)cos(ph) + (float)sin(ph) * I;
		rs = rs * 1103515245 + 12345; float u1 = (rs >> 8) / 16777216.0f + 1e-7f;
		rs = rs * 1103515245 + 12345; float u2 = (rs >> 8) / 16777216.0f;
		float g = sqrtf(-2 * logf(u1)) * (float)na * 0.7071f;
		x += g * cosf(2 * (float)M_PI * u2) + g * sinf(2 * (float)M_PI * u2) * I;
		demod_wfm(c, x);
		while (c->a_fill > 0 && na_out < 8 * AR) { aout[na_out++] = c->aud[c->a_rd * 2]; c->a_rd = (c->a_rd + 1) % AUD_FRAMES; c->a_fill--; }
	}
	/* audio: second cycle (t 4..8 s would be beyond; use t 4.5..5.5 tone? the program repeats every 4 s:
	   tone 4.0-6.0 not generated (N = 6 s), so: tone window 0.8..1.8 s ... use last full cycle 2..6 s:
	   silence 2.0-4.0 s, tone 4.0-6.0 s). Audio is delayed by filters/NR (< 50 ms). */
	int sr = AR;
	int ts = (int)(4.6 * sr), te = (int)(5.6 * sr), ss = (int)(2.6 * sr), se = (int)(3.6 * sr);
	if (na_out < te) { *sinad = *hiss = NAN; return; }
	double sc = 0, sn = 0, tot = 0; int M = te - ts;
	for (int i = 0; i < M; i++) { double v = aout[ts + i]; double w = 2 * M_PI * 1000.0 * i / sr; sc += v * cos(w); sn += v * sin(w); }
	sc *= 2.0 / M; sn *= 2.0 / M;
	for (int i = 0; i < M; i++) { double v = aout[ts + i], w = 2 * M_PI * 1000.0 * i / sr; double r = v - sc * cos(w) - sn * sin(w); tot += r * r; }
	double sig = (sc * sc + sn * sn) / 2;
	double h = 0; for (int i = ss; i < se; i++) { double v = aout[i]; h += v * v; } h /= (se - ss);
	*sinad = 10 * log10(sig / (tot / M + 1e-20));
	*hiss = 10 * log10(h / sig + 1e-20);
	free(c->aud); free(c);
}

int main(void)
{
	printf("CNR    mode     SINAD off  hiss off | NR1 SINAD/hiss | NR2 SINAD/hiss | NR3 SINAD/hiss   (hiss rel. tone, dB)\n");
	for (int st = 0; st <= 1; st++)
	for (double cnr = 6; cnr <= 30; cnr += 4) {
		double s[4], h[4];
		for (int nr = 0; nr < 4; nr++) run(cnr, nr, st, &s[nr], &h[nr]);
		printf("%4.0f  %-7s  %6.1f  %7.1f   | %5.1f %6.1f   | %5.1f %6.1f   | %5.1f %6.1f\n", cnr, st ? "stereo" : "mono",
			s[0], h[0], s[1], h[1], s[2], h[2], s[3], h[3]);
	}
	return 0;
}
