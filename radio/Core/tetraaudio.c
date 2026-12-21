/*
 * tetraaudio - turn decoded TETRA TCH/S speech frames into 8 kHz PCM via OpenACELP.
 * Each time slot gives two 137-bit frames -> 2 x 240 = 480 samples (60 ms). GPL-3.0-or-later
 * (links OpenACELP, which is GPL-3.0-or-later).
 */
#include "tetravoice_cfg.h"
#ifdef TETRA_VOICE   /* needs vendor/openacelp (GPL-3.0-or-later), not shipped; see README */
#include "tetraaudio.h"
#include "openacelp.h"
#include <stdlib.h>

struct tetra_audio {
	oa_dec_t dec;
	tetra_pcm_cb cb;
	void *user;
};

tetra_audio *tetra_audio_new(void) {
	tetra_audio *a = calloc(1, sizeof *a);
	if (a) oa_dec_init(&a->dec, &oa_tables_tetra);
	return a;
}
void tetra_audio_free(tetra_audio *a) { free(a); }
void tetra_audio_set_cb(tetra_audio *a, tetra_pcm_cb cb, void *user) { if (a) { a->cb = cb; a->user = user; } }

/* tetra_voice_cb: one TCH/S slot = frame A then frame B */
void tetra_audio_frames(void *user, const uint8_t *fa, const uint8_t *fb) {
	tetra_audio *a = user;
	if (!a) return;
	int16_t pcm[OA_FRAME_SAMPLES];
	oa_dec_frame(&a->dec, fa, 0, pcm);
	if (a->cb) a->cb(a->user, pcm, OA_FRAME_SAMPLES);
	oa_dec_frame(&a->dec, fb, 0, pcm);
	if (a->cb) a->cb(a->user, pcm, OA_FRAME_SAMPLES);
}
#endif
