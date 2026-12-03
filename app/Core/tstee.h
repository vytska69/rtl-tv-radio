/* Transport stream tee: feeds the local player and (optionally) a pipe to the iPhone streamer. */
#ifndef TSTEE_H
#define TSTEE_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
	void *player;          /* player_t* or NULL */
	volatile int fd;       /* non-blocking write end of the streamer pipe, -1 = off */
	volatile unsigned long dropped;
	volatile unsigned long written, calls;
} ts_tee;
/* matches dvb_ts_cb */
void ts_tee_cb(const uint8_t *data, size_t len, void *tee);
#endif
