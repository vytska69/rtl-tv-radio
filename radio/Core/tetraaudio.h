/* tetraaudio - TETRA TCH/S speech frames -> 8 kHz PCM (OpenACELP). GPL-3.0-or-later */
#ifndef TETRAAUDIO_H
#define TETRAAUDIO_H
#include <stdint.h>
typedef struct tetra_audio tetra_audio;
typedef void (*tetra_pcm_cb)(void *user, const int16_t *pcm, int n);
tetra_audio *tetra_audio_new(void);
void tetra_audio_free(tetra_audio *a);
void tetra_audio_set_cb(tetra_audio *a, tetra_pcm_cb cb, void *user);
/* use as the tetra_voice_cb (matches its signature): user must be the tetra_audio* */
void tetra_audio_frames(void *user, const uint8_t *fa, const uint8_t *fb);
#endif
