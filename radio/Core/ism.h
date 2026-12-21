/*
 * ism - 433/868 MHz ISM band device decoder (OOK + FSK pulses). GPL-3.0-or-later
 *
 * rtl_433-style: a pulse detector turns the band into pulse/gap trains, an analyser
 * classifies the modulation (PWM / PPM / NRZ) and slices bit rows, then known protocols
 * (EV1527/PT2262 remotes, Nexus and Prologue thermometers) are tried; any other device
 * that repeats a code is reported raw with its timing.
 */
#ifndef ISM_H
#define ISM_H

#include "sdrcore.h"
#include <complex.h>

typedef struct ism ism;
typedef void (*ism_emit)(void *user, const sdr_item *it);

ism *ism_new(uint32_t freq);
void ism_free(ism *s);
/* one complex sample at 240 kHz, centred on the tuned frequency */
void ism_sample(ism *s, float complex z, ism_emit emit, void *user);

#endif
