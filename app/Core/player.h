/*
 * player - plays a single-program MPEG-TS fed from memory (FFmpeg decode, CoreAudio output,
 * frames handed out as CVPixelBuffers at presentation time). GPL-2.0-or-later
 */
#ifndef PLAYER_H
#define PLAYER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct player player;

enum {
	PLAYER_EV_STREAMS = 1,     /* stream list known / changed */
	PLAYER_EV_FIRST_VIDEO = 2,
	PLAYER_EV_FIRST_AUDIO = 3,
	PLAYER_EV_OPEN_FAILED = 4,
	PLAYER_EV_NO_DATA = 5,     /* no input for a while */
	PLAYER_EV_DATA_BACK = 6,
};

/* pixbuf is a CVPixelBufferRef valid only during the call (retain it to keep it) */
typedef void (*player_video_cb)(void *pixbuf, void *user);
typedef void (*player_event_cb)(int event, void *user);

typedef struct {
	int index;          /* stream index inside the container */
	int pid;
	int kind;           /* 1 video, 2 audio, 3 subtitle */
	char codec[32];
	char lang[8];
	int channels;
	int audio_description; /* visual impaired / clean audio flag */
	int width, height;
} player_track;

player *player_create(player_video_cb vcb, player_event_cb ecb, void *user);
void player_destroy(player *p);
/* matches dvb_ts_cb: feed transport stream bytes */
void player_feed(const uint8_t *data, size_t len, void *player_ptr);

/* Windows: HWND the video is drawn into (video callback is not used there) */
void player_set_window(player *p, void *hwnd);
void player_set_volume(player *p, float v); /* 0..1 (up to 2 allowed) */
void player_set_muted(player *p, int muted);
void player_set_deinterlace(player *p, int on);
void player_set_subtitles(player *p, int on);
/* preferred audio language (ISO 639-2, e.g. "lit"); empty = default */
void player_set_audio_language(player *p, const char *lang);
int player_get_tracks(player *p, player_track *out, int max);
void player_select_audio(player *p, int stream_index);
void player_select_subtitle(player *p, int stream_index); /* -1 off */
int player_current_audio(player *p);
int player_current_subtitle(player *p);
void player_video_info(player *p, int *w, int *h, double *fps, int *interlaced);

#ifdef __cplusplus
}
#endif
#endif
