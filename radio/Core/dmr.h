/*
 * dmr - ETSI DMR (TS 102 361-1) Tier II/III signalling decoder. GPL-3.0-or-later
 *
 * 4FSK 4800 symbols/s demodulation, frame sync detection (base station, mobile and direct mode),
 * colour code and TDMA slot, and the CRC-protected signalling: voice call headers and
 * terminators (group / individual call, talkgroup and radio IDs, emergency, privacy bit),
 * privacy (encryption) headers, control blocks (CSBK) and data headers.
 * Clear (unencrypted) speech is decoded with mbelib (AMBE+2) and handed to a PCM callback, 8 kHz mono.
 */
#ifndef DMR_H
#define DMR_H

#include "sdrcore.h"
#include <complex.h>

typedef struct dmr dmr;
typedef void (*dmr_emit)(void *user, const sdr_item *it);

dmr *dmr_new(uint32_t freq, double fs);
void dmr_free(dmr *d);
void dmr_sample(dmr *d, float complex z, dmr_emit emit, void *user);
typedef void (*dmr_pcm_cb)(void *user, const int16_t *pcm, int n);   /* 8 kHz mono, 160 samples per call */
void dmr_set_pcm_cb(dmr *d, dmr_pcm_cb cb, void *user);
void dmr_voice_stats(const dmr *d, unsigned *frames, unsigned *bad_frames, unsigned *clean_frames);   /* AMBE frames: all, >6 bit errors, error-free */

/* counters for tests: syncs found, CRC-valid signalling blocks, voice bursts */
void dmr_stats(const dmr *d, unsigned *syncs, unsigned *blocks_ok, unsigned *voice);
int dmr_colour_code(const dmr *d);       /* -1 until a CRC-valid block was seen */

/* coding helpers, exposed for the test encoder */
void dmr_bptc196_encode(const uint8_t *data96, uint8_t *out196);  /* bits 0/1, interleaved, transmit order */
int dmr_bptc196_decode(const uint8_t *in196, uint8_t *data96);    /* returns number of corrected bits, -1 if uncorrectable */
void dmr_rs129_parity(const uint8_t *lc9, uint8_t *par3);
uint16_t dmr_crc_ccitt(const uint8_t *bytes, int n);
uint32_t dmr_golay2008_encode(int data8);                          /* 20-bit codeword, data in the top 8 bits */
uint8_t dmr_hamming743(int data4);                                  /* CACH TACT: 4 data bits -> 7-bit codeword */

#endif
