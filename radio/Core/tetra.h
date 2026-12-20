/*
 * tetra - TETRA downlink cell information (network identity only). GPL-2.0-or-later
 *
 * Decodes the synchronization burst of a TETRA base station (BSCH: SYNC + D-MLE-SYNC and,
 * when present, the BNCH: SYSINFO + D-MLE-SYSINFO) per ETSI EN 300 392-2: country/network
 * code, colour code, location area, carrier, services and whether air interface encryption
 * is offered. It does not decode traffic or speech.
 */
#ifndef TETRA_H
#define TETRA_H

#include "sdrcore.h"
#include <complex.h>

typedef struct tetra tetra;
typedef void (*tetra_emit)(void *user, const sdr_item *it);
/* two decoded 137-bit speech frames (0/1) from one TCH/S time slot */
typedef void (*tetra_voice_cb)(void *user, const uint8_t *frameA, const uint8_t *frameB);

tetra *tetra_new(uint32_t freq, double fs);
void tetra_free(tetra *t);
/* one complex sample, centred on the tuned carrier */
void tetra_sample(tetra *t, float complex z, tetra_emit emit, void *user);
/* counters for tests: synchronization bursts found, BSCH and BNCH blocks passing CRC */
void tetra_stats(const tetra *t, unsigned *syncs, unsigned *bsch_ok, unsigned *bnch_ok);
/* frequency offset currently corrected, Hz */
double tetra_offset_hz(const tetra *t);
/* normal-burst SCH/F+SCH/HD blocks passing CRC, and MAC-RESOURCE traffic grants seen */
unsigned tetra_schf_ok(const tetra *t);
unsigned tetra_calls(const tetra *t);
int tetra_last_enc(const tetra *t);   /* encryption mode of last grant: -1 none, 0 clear, >0 encrypted */
unsigned tetra_tchs_ok(const tetra *t);  /* full-slot speech bursts whose channel CRC passed */
void tetra_set_voice_cb(tetra *t, tetra_voice_cb cb, void *user);

/* channel coding helpers, exposed for the test encoder */
void tetra_scramble_seq(uint32_t ecc30, uint8_t *p, int n);   /* ecc30: e(1) in bit 29 */
uint16_t tetra_crc16(const uint8_t *bits, int n);             /* (K1+16,K1) code parity, f(15) first in bit 15 */

#endif
