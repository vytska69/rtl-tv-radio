#include <stdio.h>
#include <unistd.h>
#include <math.h>
#include "../Core/sdrcore.h"
int main(void) {
	char err[64]; sdr_ctx *c = sdr_open(0, err, sizeof err); if (!c) return 1;
	sdr_set_muted(c, 1);
	sdr_set_mode(c, SDR_WFM, 0); sdr_tune(c, 93400000);
	sdr_set_gain(c, -1); sleep(3);
	sdr_status s; sdr_get_status(c, &s);
	printf("93.4 auto gain: SNR %.1f dB, FM bandwidth %d kHz\n", s.snr_db, sdr_fm_bandwidth(c) / 1000);
	int g = sdr_optimize_gain(c, NULL); sleep(2);
	sdr_get_status(c, &s); sdr_rds r; sdr_get_rds(c, &r);
	printf("optimized gain %.1f dB: SNR %.1f dB, overload %d, FM bandwidth %d kHz, PS '%s'\n", g / 10.0, s.snr_db, s.overload, sdr_fm_bandwidth(c) / 1000, r.ps);
	sdr_set_mode(c, SDR_AM, 9000); sdr_tune(c, 1413000); sdr_set_gain(c, -1);
	for (int mode = 0; mode < 3; mode++) {
		sdr_set_noise_reduction(c, mode == 0 ? 0 : 3); sdr_set_sync_am(c, mode == 2);
		sleep(4);
		sdr_get_status(c, &s);
		printf("1413 kHz %s: SNR %.1f dB\n", mode == 0 ? "plain AM" : mode == 1 ? "AM + NR high" : "SAM + NR high", s.snr_db);
	}
	sdr_close(c); return 0; }
