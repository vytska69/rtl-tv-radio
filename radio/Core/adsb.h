/*
 * adsb - 1090 MHz Mode S / ADS-B extended squitter decoder for RTL-SDR. GPL-3.0-or-later
 *
 * Classic 2.0 MS/s, 2-samples-per-bit PPM demodulation (dump1090 family algorithm,
 * independently implemented): magnitude -> preamble correlation -> 112/56-bit slice ->
 * Mode S CRC-24 -> decode DF11 (all-call) and DF17/18 extended squitter (identification,
 * airborne position via global CPR, airborne velocity). Keeps a small aircraft table so a
 * position needs an even+odd CPR frame pair, then emits merged items for the app.
 */
#ifndef ADSB_H
#define ADSB_H

#include "sdrcore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADSB_FS 2000000   /* device sample rate this decoder wants */

typedef struct adsb adsb;
typedef void (*adsb_emit)(void *user, const sdr_item *it);

adsb *adsb_new(void);
void adsb_free(adsb *a);
/* Feed interleaved 8-bit IQ (as the RTL delivers it). Calls emit for every decoded item. */
void adsb_process(adsb *a, const unsigned char *iq, int len, adsb_emit emit, void *user);

#ifdef __cplusplus
}
#endif
#endif
