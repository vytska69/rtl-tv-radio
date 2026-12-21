/*
 * dab_audio - audio decoders for the DAB receiver: HE-AAC v2 with the 960-sample transform (DAB+)
 * and MPEG-1/2 Audio Layer II (DAB). GPL-3.0-or-later
 *
 * Apple builds use AudioToolbox (system codec). Other platforms get a stub that decodes nothing
 * (a portable decoder, e.g. faad2 for AAC-960, could be plugged in behind the same interface).
 */
#ifndef DAB_AUDIO_H
#define DAB_AUDIO_H

#include <stdint.h>

typedef struct dab_adec dab_adec;

/* DAB+: dac_rate48 (1 = 48 kHz output, 0 = 32 kHz), sbr, ps, stereo core (aac_channel_mode) */
dab_adec *dab_adec_new_aac(int dac_rate48, int sbr, int ps, int stereo);
/* DAB: Layer II at the given sample rate (48000/24000/32000...) and channel count (1/2) */
dab_adec *dab_adec_new_mp2(int sample_rate, int channels);
/* Decode one AU / one Layer II frame. Writes interleaved stereo int16 (mono is duplicated) into
   pcm (room for max_frames per channel). Returns frames per channel, 0 if none yet, -1 on error. */
int dab_adec_decode(dab_adec *a, const uint8_t *data, int len, int16_t *pcm, int max_frames, int *rate);
void dab_adec_free(dab_adec *a);

#endif
