/*
 * Feeds a transport stream file to the player in rtltvcore.dll at its own speed and checks that the picture reaches
 * the window. Usage: playtest <folder with rtltvcore.dll> <file.ts> <seconds>. Exit code 0 = played.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "player.h"

static volatile LONG seen[16];
static void on_event(int ev, void *user) { (void)user; if (ev >= 0 && ev < 16) InterlockedIncrement(&seen[ev]); }

#define FN(name) __typeof__(name) *p_##name = (__typeof__(name) *)(void *)GetProcAddress(dll, #name); \
	if (!p_##name) { printf("missing export: %s\n", #name); return 2; }

/* number of different colours on a grid over the window: 1 = nothing was drawn */
static int colours(HWND w)
{
	COLORREF c[256];
	int n = 0;
	RECT r;
	GetClientRect(w, &r);
	HDC dc = GetDC(w);
	for (int y = 0; y < 12; y++) for (int x = 0; x < 16; x++) {
		COLORREF v = GetPixel(dc, (2 * x + 1) * r.right / 32, (2 * y + 1) * r.bottom / 24);
		int i = 0;
		while (i < n && c[i] != v) i++;
		if (i == n) c[n++] = v;
	}
	ReleaseDC(w, dc);
	return n;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc < 4) return 2;
	SetDllDirectoryA(argv[1]);
	HMODULE dll = LoadLibraryA("rtltvcore.dll");
	if (!dll) { printf("rtltvcore.dll does not load: error %lu\n", GetLastError()); return 2; }
	FN(player_create) FN(player_destroy) FN(player_feed) FN(player_set_window) FN(player_get_tracks) FN(player_video_info)

	FILE *f = fopen(argv[2], "rb");
	if (!f) { printf("cannot open %s\n", argv[2]); return 2; }
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	rewind(f);
	double secs = atof(argv[3]);

	HWND w = CreateWindowExA(WS_EX_TOPMOST, "STATIC", "playtest", WS_POPUP | WS_VISIBLE, 0, 0, 640, 360, NULL, NULL, GetModuleHandleA(NULL), NULL);
	player *p = p_player_create(NULL, on_event, NULL);
	if (!p || !w) { printf("no player or window\n"); return 2; }
	p_player_set_window(p, w);

	static uint8_t buf[188 * 2048];
	long fed = 0;
	int best = 0, changes = 0;
	COLORREF last = 0;
	ULONGLONG t0 = GetTickCount64();
	while (GetTickCount64() - t0 < (ULONGLONG)(secs * 1000)) {
		MSG m;
		while (PeekMessage(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessage(&m); }
		long due = (long)((double)size * (double)(GetTickCount64() - t0) / (secs * 1000) / 188) * 188;
		while (fed < due) {
			size_t want = (size_t)(due - fed) < sizeof buf ? (size_t)(due - fed) : sizeof buf;
			size_t r = fread(buf, 1, want, f);
			if (!r) break;
			p_player_feed(buf, r, p);
			fed += (long)r;
		}
		int n = colours(w);
		if (n > best) best = n;
		HDC dc = GetDC(w);
		COLORREF c = GetPixel(dc, 320, 180);
		ReleaseDC(w, dc);
		if (c != last) { changes++; last = c; }
		Sleep(20);
	}
	FILETIME a, b, k, u;
	GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
	double cpu = (((ULONGLONG)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((ULONGLONG)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 1e7;

	int vw = 0, vh = 0, il = 0;
	double fps = 0;
	p_player_video_info(p, &vw, &vh, &fps, &il);
	player_track tr[8];
	int nt = p_player_get_tracks(p, tr, 8);
	for (int i = 0; i < nt; i++) printf("track %d: kind %d, %s\n", i, tr[i].kind, tr[i].codec);
	printf("video %dx%d %.1f fps, interlaced %d; %d colours in the window, centre changed %d times; first video %ld, first audio %ld; %.1f s of CPU in %.0f s\n",
		vw, vh, fps, il, best, changes, seen[PLAYER_EV_FIRST_VIDEO], seen[PLAYER_EV_FIRST_AUDIO], cpu, secs);
	p_player_destroy(p);
	int ok = vw > 0 && best > 8 && seen[PLAYER_EV_FIRST_VIDEO] > 0 && nt >= 2;
	printf(ok ? "PLAYED\n" : "NOT PLAYED\n");
	return ok ? 0 : 1;
}
