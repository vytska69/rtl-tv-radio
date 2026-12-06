/* nrdemo IN.wav(48k mono s16) OUT.wav CNR_dB NR_LEVEL STEREO: FM-modulate the program, add noise, demodulate
   with the real WFM chain, write the audio (48 kHz stereo s16). */
#include "../Core/sdrcore.c"
static void wav_hdr(FILE *f, int frames) {
	int ch = 2, sr = AR, bps = 16, br = sr * ch * 2, da = frames * ch * 2;
	fwrite("RIFF", 1, 4, f); int v = 36 + da; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
	v = 16; fwrite(&v, 4, 1, f); short s = 1; fwrite(&s, 2, 1, f); s = ch; fwrite(&s, 2, 1, f);
	fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f); s = ch * 2; fwrite(&s, 2, 1, f); s = bps; fwrite(&s, 2, 1, f);
	fwrite("data", 1, 4, f); fwrite(&da, 4, 1, f);
}
int main(int argc, char **argv) {
	FILE *fi = fopen(argv[1], "rb"); fseek(fi, 0, SEEK_END); long sz = ftell(fi); fseek(fi, 44, SEEK_SET);
	int ns = (sz - 44) / 2; short *in = malloc(ns * 2); fread(in, 2, ns, fi); fclose(fi);
	double cnr = atof(argv[3]); int nr = atoi(argv[4]), st = atoi(argv[5]);
	sdr_ctx *c = calloc(1, sizeof *c);
	pthread_mutex_init(&c->lk, NULL); pthread_mutex_init(&c->a_lk, NULL);
	c->aud = calloc(AUD_FRAMES * 2, sizeof(float)); c->tap_fd = -1;
	c->mode = SDR_WFM; c->bw = 200000; c->freq = 100000000; c->deemph_us = 50; c->stereo_on = st;
	c->adaptive_fm = 0; c->snr_db = 40; c->nr_level = nr;
	configure(c); wfm_set_bw(c, 236000);
	int N = (int)((long)ns * FS2 / 48000);
	short *out = malloc(sizeof(short) * 2 * (ns + AR)); int no = 0;
	double ph = 0, pp = 0, pe = 0, a = 1 - exp(-1.0 / (FS2 * 50e-6)); unsigned rs = 7;
	double na = pow(10, -cnr / 20) * sqrt(236000.0 / FS2);
	for (int n = 0; n < N; n++) {
		double p = in[(long)n * 48000 / FS2] / 32768.0 * 1.6;
		double pre = p + (p - pe) / a * 0.0; pe = p;           /* (no pre-emphasis: speech is fine) */
		pp += 2 * M_PI * 19000.0 / FS2;
		double mpx = 0.8 * pre + (st ? 0.1 * sin(pp) : 0);
		ph += 2 * M_PI * 75000.0 * mpx / FS2;
		cf x = (float)cos(ph) + (float)sin(ph) * I;
		rs = rs * 1103515245 + 12345; float u1 = (rs >> 8) / 16777216.0f + 1e-7f;
		rs = rs * 1103515245 + 12345; float u2 = (rs >> 8) / 16777216.0f;
		float g = sqrtf(-2 * logf(u1)) * (float)na * 0.7071f;
		x += g * cosf(2 * (float)M_PI * u2) + g * sinf(2 * (float)M_PI * u2) * I;
		demod_wfm(c, x);
		while (c->a_fill > 0) {
			for (int k = 0; k < 2; k++) { float v = c->aud[c->a_rd * 2 + k] * 2.0f; if (v > 1) v = 1; if (v < -1) v = -1; if (no < 2 * ns) out[no++] = (short)(v * 32767); }
			c->a_rd = (c->a_rd + 1) % AUD_FRAMES; c->a_fill--;
		}
	}
	FILE *fo = fopen(argv[2], "wb"); wav_hdr(fo, no / 2); fwrite(out, 2, no, fo); fclose(fo);
	return 0;
}
