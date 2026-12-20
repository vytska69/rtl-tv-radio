/* flex - FLEX pager decoder (1600/3200/6400 bps, 2- and 4-level FSK). GPL-2.0-or-later */
#pragma once
#include "digital.h"

typedef struct flexdec flexdec;

/* fs: rate of the FM discriminator samples fed to flex_sample (24 kHz in digital.c) */
flexdec *flex_new(double fs);
void flex_free(flexdec *f);
/* f: FM discriminator output (radians per sample) */
void flex_sample(flexdec *f, float v, uint32_t freq, dig_emit emit, void *user);
