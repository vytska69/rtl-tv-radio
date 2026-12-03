#include <stdio.h>
#include <unistd.h>
#include <CoreVideo/CoreVideo.h>
#include "../Core/dvbcore.h"
#include "../Core/player.h"
static int frames, w, h;
static void vcb(void *pb, void *u) { frames++; w = (int)CVPixelBufferGetWidth(pb); h = (int)CVPixelBufferGetHeight(pb); }
static void ecb(int e, void *u) { fprintf(stderr, "event %d\n", e); }
int main(int argc, char **argv) {
	char err[64];
	double mhz = argc > 1 ? atof(argv[1]) : 658;
	int sid = argc > 2 ? atoi(argv[2]) : 3;
	dvb_ctx *c = dvb_open(0, -1, 0, err, sizeof err);
	if (!c) { printf("open failed %s\n", err); return 1; }
	int l = dvb_tune(c, (uint32_t)(mhz * 1e6), 8000000, 3000);
	printf("locked %d\n", l);
	int n = dvb_wait_services(c, 8000);
	dvb_service s[64]; n = dvb_get_services(c, s, 64);
	for (int i = 0; i < n; i++) printf("svc %d lcn %d type %d scr %d v%d a%d %s / %s\n", s[i].sid, s[i].lcn, s[i].type, s[i].scrambled, s[i].has_video, s[i].has_audio, s[i].name, s[i].provider);
	if (sid <= 0) for (int i = 0; i < n; i++) if (s[i].has_video && !s[i].scrambled) { sid = s[i].sid; break; }
	printf("playing sid %d\n", sid);
	player *p = player_create(vcb, ecb, NULL);
	player_set_volume(p, 0.3f);
	dvb_select_service(c, sid, player_feed, p);
	for (int k = 0; k < 8; k++) { sleep(1); dvb_signal sg; dvb_get_signal(c, &sg); printf("t=%d frames=%d %dx%d cnr=%.1f per=%.3f\n", k, frames, w, h, sg.cnr, sg.per); }
	player_track t[32]; int nt = player_get_tracks(p, t, 32);
	for (int i = 0; i < nt; i++) printf("track %d kind %d %s %s ch%d\n", t[i].index, t[i].kind, t[i].codec, t[i].lang, t[i].channels);
	dvb_select_service(c, -1, NULL, NULL);
	player_destroy(p);
	dvb_event *ev; int ne = dvb_epg_snapshot(c, &ev);
	printf("epg events %d\n", ne);
	for (int i = 0; i < ne && i < 6; i++) printf("  sid %d %lld +%d %s | %.60s\n", ev[i].sid, (long long)ev[i].start, ev[i].duration, ev[i].title, ev[i].text);
	dvb_epg_free(ev, ne);
	dvb_close(c);
	return 0;
}
