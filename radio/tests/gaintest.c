#include <stdio.h>
#include <unistd.h>
#include "../Core/sdrcore.h"
int main(void) {
	char err[64]; sdr_ctx *c = sdr_open(0, err, sizeof err); if (!c) return 1;
	sdr_set_muted(c, 1); sdr_set_mode(c, SDR_WFM, 0); sdr_tune(c, 93400000);
	int gains[] = {300, 496, 600, 735};
	for (int i = 0; i < 4; i++) {
		sdr_set_gain(c, gains[i]); usleep(2500000);
		sdr_status s; sdr_get_status(c, &s); sdr_rds r; sdr_get_rds(c, &r);
		printf("gain %.1f dB: level %.1f dBFS, snr %.1f dB, overload %d, rds groups %u bad %u ps '%s'\n", gains[i] / 10.0, s.level_db, s.snr_db, s.overload, r.groups, r.bad_blocks, r.ps);
		sdr_reset_rds(c);
	}
	sdr_close(c); return 0; }
