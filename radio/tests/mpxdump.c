#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../Core/sdrcore.h"
int main(int argc, char **argv) {
	char err[64]; sdr_ctx *c = sdr_open(0, err, sizeof err); if (!c) return 1;
	sdr_set_muted(c, 1); sdr_set_mode(c, SDR_WFM, 0); sdr_tune(c, (uint32_t)(atof(argv[1]) * 1e6));
	for (int t = 0; t < 60; t++) { usleep(100000); }
	sdr_rds r; sdr_get_rds(c, &r);
	printf("sync %d groups %u bad %u PS '%s' partial '%s' RT '%s' PI %04X\n", r.synced, r.groups, r.bad_blocks, r.ps, r.ps_partial, r.rt, r.pi);
	sdr_close(c); return 0; }
