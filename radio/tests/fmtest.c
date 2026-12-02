#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/sdrcore.h"
int main(int argc, char **argv) {
	char err[64];
	sdr_ctx *c = sdr_open(0, err, sizeof err);
	if (!c) { printf("open %s\n", err); return 1; }
	sdr_set_muted(c, 1);
	float *sp; double f0, bw;
	int n = sdr_sweep(c, 87.5e6, 108.1e6, 5000, &sp, &f0, &bw, NULL, NULL, NULL);
	/* level per 100 kHz channel */
	typedef struct { double f, lvl; } st;
	st s[300]; int ns = 0;
	double floor_ = 0; { float tmp[8192]; int m = n < 8192 ? n : 8192; for (int i=0;i<m;i++) tmp[i]=sp[i*n/m]; 
	  for (int i=0;i<m;i++) for(int j=i+1;j<m;j++) if(tmp[j]<tmp[i]){float t=tmp[i];tmp[i]=tmp[j];tmp[j]=t;} floor_=tmp[m/5]; }
	for (double f = 87.6e6; f <= 108.0e6 + 1; f += 100e3) {
		int a = (int)((f - 60e3 - f0) / bw), b = (int)((f + 60e3 - f0) / bw);
		double mx = -200; for (int i = a; i <= b && i < n; i++) if (i >= 0 && sp[i] > mx) mx = sp[i];
		s[ns].f = f; s[ns].lvl = mx - floor_; ns++;
	}
	sdr_free(sp);
	/* local maxima above 15 dB */
	int cand[60], nc = 0;
	for (int i = 1; i < ns - 1 && nc < 60; i++)
		if (s[i].lvl > 15 && s[i].lvl >= s[i-1].lvl && s[i].lvl >= s[i+1].lvl) cand[nc++] = i;
	printf("%d candidates (floor %.1f dB)\n", nc, floor_);
	int limit = argc > 1 ? atoi(argv[1]) : 6;
	/* strongest first */
	for (int i = 0; i < nc; i++) for (int j = i+1; j < nc; j++) if (s[cand[j]].lvl > s[cand[i]].lvl) { int t=cand[i]; cand[i]=cand[j]; cand[j]=t; }
	sdr_set_mode(c, SDR_WFM, 0);
	for (int k = 0; k < nc && k < limit; k++) {
		double f = s[cand[k]].f;
		sdr_tune(c, (uint32_t)f);
		sdr_rds r; sdr_status st_;
		int t;
		for (t = 0; t < 50; t++) { usleep(100000); sdr_get_rds(c, &r); if (r.ps[0] && t > 15) break; }
		sdr_get_status(c, &st_);
		printf("%.1f MHz lvl %.0f dB snr %.0f stereo %d | sync %d groups %u bad %u PI %04X PTY %d PS '%s' (partial '%s') RT '%s'\n",
			f/1e6, s[cand[k]].lvl, st_.snr_db, st_.stereo, r.synced, r.groups, r.bad_blocks, r.pi, r.pty, r.ps, r.ps_partial, r.rt);
		fflush(stdout);
	}
	sdr_close(c);
	return 0;
}
