/*
 * digital - narrowband digital decoders for sdrcore (AIS, POCSAG, ...). GPL-3.0-or-later
 *
 * Fed complex baseband at DIG_FS (the second-stage decimated rate, centred on the
 * tuned frequency). Each decoder does its own channelisation, demod and framing and
 * emits sdr_item records through the callback.
 */
#ifndef DIGITAL_H
#define DIGITAL_H

#include "sdrcore.h"
#include <complex.h>

#define DIG_FS 240000      /* input sample rate (matches sdrcore stage-2 decimation) */

typedef struct digital digital;
typedef void (*dig_emit)(void *user, const sdr_item *it);
/* decoded audio (currently TETRA clear voice): mono int16 PCM at the given rate */
typedef void (*dig_audio_cb)(void *user, const int16_t *pcm, int n, int rate);

digital *dig_new(int mode, uint32_t freq);
void dig_free(digital *d);
void dig_set_freq(digital *d, uint32_t freq);
/* route decoded audio (TETRA TCH/S) to the host; must be set after dig_new */
void dig_set_audio_cb(digital *d, dig_audio_cb cb, void *user);

/* Feed one block of complex baseband samples (interleaved re,im as floats). */
void dig_process(digital *d, const float *iq, int nframes, dig_emit emit, void *user);
void dig_process1(digital *d, float re, float im, dig_emit emit, void *user);
/* the LRPT image decoder when in SDR_LRPT mode, else NULL */
struct lrpt *dig_lrpt(digital *d);

#endif
