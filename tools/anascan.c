/* anascan – look for analogue TV transmitters (PAL/SECAM) 47–862 MHz.
 * An analogue channel shows a very narrow, strong vision carrier 1.25 MHz above the channel's lower edge
 * and an FM sound carrier 5.5 (B/G), 6.0 (I) or 6.5 MHz (D/K, L) above it. DVB-T looks like a flat 7.6 MHz block.
 *   anascan [gain_tenths] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../radio/Core/sdrcore.h"

static int cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

static float *sp; static int nb; static double f0, df;
static float at(double f, double win)   /* max in [f-win, f+win] */
{
	int a = (int)((f - win - f0) / df), b = (int)((f + win - f0) / df);
	float m = -200;
	for (int i = a; i <= b; i++) if (i >= 0 && i < nb && sp[i] > m) m = sp[i];
	return m;
}
static float floor_of(double lo, double hi)
{
	int a = (int)((lo - f0) / df), b = (int)((hi - f0) / df);
	if (a < 0) a = 0;
	if (b >= nb) b = nb - 1;
	int n = b - a + 1;
	if (n < 4) return -200;
	float *t = malloc(sizeof(float) * n);
	memcpy(t, sp + a, sizeof(float) * n);
	qsort(t, n, sizeof(float), cmpf);
	float m = t[n / 2];
	free(t);
	return m;
}

int main(int argc, char **argv)
{
	char err[64];
	sdr_ctx *c = sdr_open(0, err, sizeof err);
	if (!c) { printf("open: %s\n", err); return 1; }
	sdr_set_gain(c, argc > 1 ? atoi(argv[1]) : 400);
	nb = sdr_sweep(c, 46e6, 863e6, 20e3, &sp, &f0, &df, NULL, NULL, NULL);
	if (nb <= 0) { printf("sweep failed\n"); return 1; }
	int found = 0;
	/* European channel rasters: VHF I (E2–E4, 7 MHz from 47), VHF III (E5–E12, 7 MHz from 174), UHF (21–69, 8 MHz from 470),
	   OIRT R1–R12 (8 MHz) used in the former USSR */
	struct { const char *name; double edge; } ch[160]; int n = 0;
	for (int k = 2; k <= 4; k++) { ch[n].edge = 47e6 + (k - 2) * 7e6; ch[n++].name = "E"; }
	for (int k = 5; k <= 12; k++) { ch[n].edge = 174e6 + (k - 5) * 7e6; ch[n++].name = "E"; }
	double oirt[] = {48.5e6, 58e6, 76e6, 84e6, 92e6, 174e6, 182e6, 190e6, 198e6, 206e6, 214e6, 222e6};
	for (int k = 0; k < 12; k++) { ch[n].edge = oirt[k]; ch[n++].name = "R"; }
	for (int k = 21; k <= 69; k++) { ch[n].edge = 470e6 + (k - 21) * 8e6; ch[n++].name = "U"; }
	printf("swept %.0f–%.0f MHz, %d points\n", f0 / 1e6, (f0 + nb * df) / 1e6, nb);
	for (int i = 0; i < n; i++) {
		double vis = ch[i].edge + 1.25e6;
		float fl = floor_of(ch[i].edge - 1e6, ch[i].edge + 9e6);
		float pv = at(vis, 60e3);
		float s55 = at(vis + 5.5e6, 60e3), s60 = at(vis + 6.0e6, 60e3), s65 = at(vis + 6.5e6, 60e3);
		float sm = fmaxf(s55, fmaxf(s60, s65));
		const char *std = sm == s55 ? "B/G" : sm == s60 ? "I" : "D/K";
		/* sharp vision carrier well above the channel floor, plus a sound carrier */
		if (pv - fl > 12 && sm - fl > 6) {
			printf("ANALOGUE? %s %.2f MHz vision carrier %.1f dB over floor, sound %s %.1f dB\n",
				ch[i].name, vis / 1e6, pv - fl, std, sm - fl);
			found++;
		}
	}
	printf("%d candidate(s)\n", found);
	/* for reference: the 6 channels with the most pronounced vision-carrier peak */
	double best[6] = {-99, -99, -99, -99, -99, -99}; int bi[6] = {-1, -1, -1, -1, -1, -1};
	for (int i = 0; i < n; i++) {
		double vis = ch[i].edge + 1.25e6;
		double d = at(vis, 60e3) - floor_of(ch[i].edge - 1e6, ch[i].edge + 9e6);
		for (int k = 0; k < 6; k++) if (d > best[k]) { for (int m = 5; m > k; m--) { best[m] = best[m - 1]; bi[m] = bi[m - 1]; } best[k] = d; bi[k] = i; break; }
	}
	for (int k = 0; k < 6; k++) if (bi[k] >= 0) {
		double vis = ch[bi[k]].edge + 1.25e6; float fl = floor_of(ch[bi[k]].edge - 1e6, ch[bi[k]].edge + 9e6);
		printf("  %s %.2f MHz: peak %.1f dB over floor, sound +5.5 %.1f / +6.0 %.1f / +6.5 %.1f dB\n", ch[bi[k]].name, vis / 1e6, best[k],
			at(vis + 5.5e6, 60e3) - fl, at(vis + 6.0e6, 60e3) - fl, at(vis + 6.5e6, 60e3) - fl);
	}
	/* strongest narrow carriers anywhere (for reference) */
	return 0;
}
