#include <stdio.h>
#include <stdlib.h>
#include "rtl-sdr.h"
int main(int c, char **v) {
	rtlsdr_dev_t *d; if (rtlsdr_open(&d, 0) < 0) return 1;
	rtlsdr_set_sample_rate(d, 1920000); rtlsdr_set_tuner_gain_mode(d, 0);
	rtlsdr_set_center_freq(d, (uint32_t)atoi(v[1])); rtlsdr_reset_buffer(d);
	static unsigned char b[262144]; int n, tot = 0, want = atoi(v[2]);
	rtlsdr_read_sync(d, b, sizeof b, &n);
	while (tot < want) { rtlsdr_read_sync(d, b, sizeof b, &n); fwrite(b, 1, n, stdout); tot += n; }
	rtlsdr_close(d); return 0; }
