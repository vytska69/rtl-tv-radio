/*
 * ism433 - runs the rtl_433 device decoders (vendored in Vendor/rtl_433, GPL-2.0-or-later)
 * on the ISM channel. GPL-3.0-or-later
 */
#ifndef ISM433_H
#define ISM433_H

#include "sdrcore.h"
#include <complex.h>

typedef struct ism433 ism433;
typedef void (*ism433_emit)(void *user, const sdr_item *it);

/* fs = sample rate of the complex samples fed in (240 kHz in the app) */
ism433 *ism433_new(uint32_t freq, double fs);
void ism433_free(ism433 *s);
void ism433_sample(ism433 *s, float complex z, ism433_emit emit, void *user);
/* unsigned 8-bit I/Q input (rtl_433 test recordings) */
void ism433_cu8(ism433 *s, const uint8_t *iq, unsigned n, ism433_emit emit, void *user);
/* decodes so far, number of enabled protocols */
unsigned ism433_events(const ism433 *s);
unsigned ism433_protocols(const ism433 *s);
/* seconds since the last decode (large if none) */
double ism433_since_last(const ism433 *s);

#endif
