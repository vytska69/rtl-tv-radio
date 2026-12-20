/*
 * lrpt - Meteor-M LRPT weather satellite images (137.1 / 137.9 MHz, 72 ksym/s QPSK or OQPSK).
 * GPL-2.0-or-later
 */
#ifndef LRPT_H
#define LRPT_H

#include "sdrcore.h"
#include <complex.h>

#define LRPT_WIDTH 1568            /* pixels per image line (196 blocks of 8) */
#define LRPT_CHANNELS 3

typedef struct lrpt lrpt;
typedef void (*lrpt_emit)(void *user, const sdr_item *it);

lrpt *lrpt_new(uint32_t freq, double fs);
void lrpt_free(lrpt *l);
void lrpt_sample(lrpt *l, float complex z, lrpt_emit emit, void *user);

typedef struct {
	int locked;            /* a demodulator chain is decoding frames */
	int mode;              /* 0 QPSK, 1 OQPSK (I leads), 2 OQPSK (Q leads), -1 none */
	unsigned frames_ok, frames_bad, packets;
	double freq_offset_hz;
	int apid[LRPT_CHANNELS];   /* -1 = unused */
	int rows[LRPT_CHANNELS];   /* pixel rows received per channel */
} lrpt_status;

void lrpt_get_status(const lrpt *l, lrpt_status *st);
/* copy one channel's image (LRPT_WIDTH x rows, 8-bit grey); returns rows copied */
int lrpt_copy_channel(const lrpt *l, int ch, uint8_t *dst, int max_rows);

/* building blocks, exposed for the test encoder */
void lrpt_rs_encode(const uint8_t *data223, uint8_t *parity32);
int lrpt_rs_decode(uint8_t *block255);                 /* errors fixed, -1 if uncorrectable */
void lrpt_pn(uint8_t *seq, int n);                     /* CCSDS derandomizer bytes */

#endif
