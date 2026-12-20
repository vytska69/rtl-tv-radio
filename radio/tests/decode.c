/*
 * decode - run one sdrcore decoder on a live RTL-SDR and print what it hears.
 *   decode <mode> [freq_hz|0=home] [seconds] [gain_tenths_db|-1=auto]
 *   modes: adsb ais pocsag acars aprs ism tetra lrpt
 * Build: see the comment at the end of this file.
 */
#include "../Core/sdrcore.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

static const struct { const char *n; int m; } MODES[] = {
	{ "adsb", SDR_ADSB }, { "ais", SDR_AIS }, { "pocsag", SDR_POCSAG },
	{ "acars", SDR_ACARS }, { "aprs", SDR_APRS }, { "ism", SDR_ISM },
	{ "tetra", SDR_TETRA }, { "lrpt", SDR_LRPT },
};

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: decode <adsb|ais|pocsag|acars|aprs|ism> [freq_hz] [seconds] [gain_tenths]\n"); return 2; }
	int mode = -1;
	for (size_t i = 0; i < sizeof MODES / sizeof *MODES; i++) if (!strcmp(argv[1], MODES[i].n)) mode = MODES[i].m;
	if (mode < 0) { fprintf(stderr, "unknown mode %s\n", argv[1]); return 2; }
	uint32_t freq = argc > 2 ? (uint32_t)strtoul(argv[2], 0, 10) : 0;
	if (!freq) freq = sdr_mode_home_freq(mode);
	int secs = argc > 3 ? atoi(argv[3]) : 60;
	int gain = argc > 4 ? atoi(argv[4]) : -1;

	if (sdr_device_count() < 1) { fprintf(stderr, "no RTL-SDR found\n"); return 1; }
	char err[256] = "";
	sdr_ctx *c = sdr_open(0, err, sizeof err);
	if (!c) { fprintf(stderr, "open failed: %s\n", err); return 1; }
	sdr_set_muted(c, 1);
	sdr_set_gain(c, gain);
	sdr_tune(c, freq);
	sdr_set_mode(c, mode, 0);
	printf("decoding %s on %.3f MHz for %d s, gain %s\n", argv[1], freq / 1e6, secs, gain < 0 ? "auto" : argv[4]);
	fflush(stdout);

	sdr_item it[64];
	int total = 0;
	time_t end = time(NULL) + secs;
	while (time(NULL) < end && sdr_alive(c)) {
		int n = sdr_poll_items(c, it, 64);
		for (int i = 0; i < n; i++) {
			time_t t = (time_t)it[i].t;
			struct tm tm; localtime_r(&t, &tm);
			printf("%02d:%02d:%02d  [%s] %s", tm.tm_hour, tm.tm_min, tm.tm_sec, it[i].title, it[i].text);
			if (it[i].flags & 1) printf("  (%.4f, %.4f)", it[i].lat, it[i].lon);
			printf("\n");
			total++;
		}
		fflush(stdout);
		usleep(200000);
	}
	printf("--- %d items\n", total);
	sdr_close(c);
	return 0;
}
/*
 cd radio && clang -O2 -I Core -I ../vendor/rtlsdr -I /opt/homebrew/include/libusb-1.0 \
   -I ../vendor/rtl_433/include -w tests/decode.c Core/*.c ../vendor/rtlsdr/*.c \
   ../vendor/rtl_433/src/*.c ../vendor/rtl_433/src/devices/*.c -L/opt/homebrew/lib -lusb-1.0 \
   -framework AudioToolbox -framework CoreFoundation -o tests/decode
*/
