/*
 * rs41 - Vaisala RS41 radiosonde decoder (400-406 MHz). GPL-3.0-or-later
 *
 * Weather balloons launched twice a day by met services (and tracked by hobbyists to find them
 * after landing). Open, unencrypted telemetry: GFSK 4800 bit/s, one 320- or 518-byte frame per
 * second. Decoded: serial number, frame counter, GPS position, altitude, horizontal speed,
 * climb rate, satellites, battery voltage. (RS41-SGM military frames are encrypted: reported
 * as such, not decoded.)
 */
#ifndef RS41_H
#define RS41_H

#include "sdrcore.h"
#include <complex.h>

typedef struct rs41 rs41;
typedef void (*rs41_emit)(void *user, const sdr_item *it);

rs41 *rs41_new(uint32_t freq, double fs);
void rs41_free(rs41 *r);
void rs41_sample(rs41 *r, float complex z, rs41_emit emit, void *user);

/* for tests */
void rs41_stats(const rs41 *r, unsigned *frames, unsigned *blocks_ok, unsigned *blocks_bad);
/* builds one transmit-ready (scrambled) frame from a descrambled one; len 320 or 518 */
void rs41_scramble(uint8_t *frame, int len);
uint16_t rs41_crc16(const uint8_t *p, int n);

#endif
