#include "tstee.h"
#include "player.h"
#include <unistd.h>
#include <errno.h>

void ts_tee_cb(const uint8_t *data, size_t len, void *user)
{
	ts_tee *t = user;
	if (!t) return;
	t->calls++;
	if (t->player) player_feed(data, len, t->player);
	int fd = t->fd;
	if (fd >= 0) {
		size_t off = 0;
		while (off < len) {
			ssize_t n = write(fd, data + off, len - off);
			if (n > 0) { off += (size_t)n; t->written += (unsigned long)n; continue; }
			if (n < 0 && errno == EINTR) continue;
			t->dropped += len - off;   /* streamer is behind (or gone): drop rather than block the tuner */
			break;
		}
	}
}
