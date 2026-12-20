/*
 * adsb - 1090 MHz Mode S / ADS-B decoder. See adsb.h. GPL-2.0-or-later
 */
#include "adsb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#define PREAMBLE 16          /* samples (8 us at 2 MS/s) */
#define LONG_BITS 112
#define LONG_SAMP (PREAMBLE + LONG_BITS * 2)   /* 240 */
#define MAXAC 256
#define AC_TTL 300.0         /* seconds before an aircraft is forgotten */

typedef struct {
	int used;
	uint32_t icao;
	double last;             /* last time anything was heard */
	char flight[9];
	int have_flight;
	/* CPR */
	int even_valid, odd_valid;
	double even_t, odd_t;
	unsigned even_lat, even_lon, odd_lat, odd_lon;
	int have_pos;
	double lat, lon;
	int alt;                 /* feet, 0 if unknown */
	int have_vel;
	double gs, trk;          /* ground speed kt, track deg */
} aircraft;

struct adsb {
	uint16_t mag[256 * 256];   /* |i + jq| for each interleaved byte pair */
	unsigned char tail[LONG_SAMP * 2];  /* bytes carried between calls */
	int ntail;
	aircraft ac[MAXAC];
};

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

adsb *adsb_new(void)
{
	adsb *a = calloc(1, sizeof *a);
	if (!a) return NULL;
	for (int i = 0; i < 256; i++)
		for (int q = 0; q < 256; q++) {
			double fi = (i - 127.5) / 127.5, fq = (q - 127.5) / 127.5;
			double m = sqrt(fi * fi + fq * fq) * 255.0;
			a->mag[i * 256 + q] = (uint16_t)(m > 65535 ? 65535 : m);
		}
	return a;
}

void adsb_free(adsb *a) { free(a); }

/* ---- Mode S CRC-24 (generator 0x1FFF409) ---- */

static uint32_t modes_crc(const unsigned char *msg, int bits)
{
	uint32_t rem = 0;
	int bytes = bits / 8;
	for (int i = 0; i < bytes; i++) {
		rem ^= (uint32_t)msg[i] << 16;
		for (int b = 0; b < 8; b++) {
			if (rem & 0x800000) rem = (rem << 1) ^ 0x1FFF409;
			else rem <<= 1;
			rem &= 0xFFFFFF;
		}
	}
	return rem;   /* for DF17/18 the last 3 bytes are the parity, so this is 0 when clean */
}

/* ---- CPR (compact position reporting), airborne ---- */

static int cpr_nl(double lat)
{
	if (lat < 0) lat = -lat;
	if (lat < 10.47047130) return 59;
	static const double b[] = {
		10.47047130,14.82817437,18.18626357,21.02939493,23.54504487,25.82924707,
		27.93898710,29.91135686,31.77209708,33.53993436,35.22899598,36.85025108,
		38.41241892,39.92256684,41.38651832,42.80914012,44.19454951,45.54626723,
		46.86733252,48.16039256,49.42776439,50.67150166,51.89342469,53.09516153,
		54.27817472,55.44378444,56.59318756,57.72747354,58.84763776,59.95459277,
		61.04917774,62.13216659,63.20427479,64.26616523,65.31845310,66.36171008,
		67.39646774,68.42322022,69.44242631,70.45451075,71.45986473,72.45884545,
		73.45177442,74.43893416,75.42056257,76.39684391,77.36789461,78.33374083,
		79.29428225,80.24923213,81.19801349,82.13956981,83.07199445,83.99173563,
		84.89166191,85.75541621,86.53536998,87.00000000};
	for (int i = 0; i < 58; i++) if (lat < b[i]) return 59 - (i + 1);
	return 1;
}

/* Global CPR decode from an even and an odd frame. Returns 1 on success. */
static int cpr_global(unsigned elat, unsigned elon, unsigned olat, unsigned olon,
	int last_odd, double *outlat, double *outlon)
{
	const double sc = 131072.0;  /* 2^17 */
	double dlat0 = 360.0 / 60.0, dlat1 = 360.0 / 59.0;
	double lat_e = elat / sc, lat_o = olat / sc;
	double j = floor(((59 * elat - 60 * olat) / 131072.0) + 0.5);
	double rlat0 = dlat0 * (fmod(j, 60) + lat_e);
	double rlat1 = dlat1 * (fmod(j, 59) + lat_o);
	if (rlat0 >= 270) rlat0 -= 360;
	if (rlat1 >= 270) rlat1 -= 360;
	if (cpr_nl(rlat0) != cpr_nl(rlat1)) return 0;   /* zone mismatch: wait for a fresh pair */
	double rlat = last_odd ? rlat1 : rlat0;
	int nl = cpr_nl(rlat);
	int ni_e = nl > 1 ? nl : 1;
	int ni_o = nl - 1 > 1 ? nl - 1 : 1;
	double lon_e = elon / sc, lon_o = olon / sc;
	double m = floor(((lon_e * (nl - 1)) - (lon_o * nl)) / 131072.0 + 0.5);
	double rlon;
	if (last_odd) rlon = (360.0 / ni_o) * (fmod(m, ni_o) + lon_o);
	else rlon = (360.0 / ni_e) * (fmod(m, ni_e) + lon_e);
	if (rlon >= 180) rlon -= 360;
	if (rlat < -90 || rlat > 90) return 0;
	*outlat = rlat;
	*outlon = rlon;
	return 1;
}

static int alt_decode(unsigned ac12)
{
	if (ac12 == 0) return 0;
	int q = ac12 & 0x10;
	if (q) {
		int n = ((ac12 & 0xFE0) >> 1) | (ac12 & 0xF);
		return n * 25 - 1000;
	}
	return 0;   /* Gillham (Gray) coding: rare on ADS-B, skip for now */
}

static aircraft *ac_find(adsb *a, uint32_t icao, double t)
{
	aircraft *slot = NULL;
	double oldest = 1e18;
	for (int i = 0; i < MAXAC; i++) {
		if (a->ac[i].used && a->ac[i].icao == icao) return &a->ac[i];
		if (!a->ac[i].used) { if (!slot) slot = &a->ac[i]; }
		else if (a->ac[i].last < oldest) { oldest = a->ac[i].last; if (!slot || slot->used) slot = &a->ac[i]; }
	}
	if (!slot) return NULL;
	memset(slot, 0, sizeof *slot);
	slot->used = 1;
	slot->icao = icao;
	slot->last = t;
	return slot;
}

static const char AIS_CHARSET[] =
	"#ABCDEFGHIJKLMNOPQRSTUVWXYZ#####_###############0123456789######";

static void emit_ac(aircraft *ac, adsb_emit emit, void *user)
{
	sdr_item it;
	memset(&it, 0, sizeof it);
	it.t = ac->last;
	it.kind = SDR_IT_AIRCRAFT;
	it.id = ac->icao;
	if (ac->have_flight) { memcpy(it.title, ac->flight, 9); }
	if (ac->have_pos) { it.flags |= 1; it.lat = ac->lat; it.lon = ac->lon; }
	it.v1 = ac->alt;
	if (ac->have_vel) { it.v2 = ac->gs; it.v3 = ac->trk; }
	/* a compact human line */
	char *p = it.text; int n = (int)sizeof it.text;
	int w = snprintf(p, n, "%06X", ac->icao);
	if (ac->have_flight && ac->flight[0]) w += snprintf(p + w, n - w, " %s", ac->flight);
	if (ac->alt) w += snprintf(p + w, n - w, "  %d ft", ac->alt);
	if (ac->have_pos) w += snprintf(p + w, n - w, "  %.4f,%.4f", ac->lat, ac->lon);
	if (ac->have_vel) w += snprintf(p + w, n - w, "  %.0f kt %.0f\u00b0", ac->gs, ac->trk);
	emit(user, &it);
}

static void decode_msg(adsb *a, const unsigned char *msg, int bits, adsb_emit emit, void *user)
{
	int df = msg[0] >> 3;
	double t = now_s();

	if (df == 11) {                 /* all-call reply: ICAO in the clear (bits 9-32) */
		/* PI = CRC xor interrogator id; a clean reply with II=0 leaves a zero remainder. */
		uint32_t crc = modes_crc(msg, 56);
		uint32_t icao = ((msg[1] << 16) | (msg[2] << 8) | msg[3]);
		if (crc != 0) return;
		aircraft *ac = ac_find(a, icao, t);
		if (!ac) return;
		ac->last = t;
		emit_ac(ac, emit, user);
		return;
	}

	if (df != 17 && df != 18) return;        /* only self-checking extended squitter for now */
	if (modes_crc(msg, 112) != 0) return;    /* CRC must be clean (parity = computed CRC) */

	uint32_t icao = (msg[1] << 16) | (msg[2] << 8) | msg[3];
	const unsigned char *me = msg + 4;       /* 7-byte ME field */
	int tc = me[0] >> 3;
	aircraft *ac = ac_find(a, icao, t);
	if (!ac) return;
	ac->last = t;

	if (tc >= 1 && tc <= 4) {                /* identification: 8-char callsign */
		uint64_t d = 0;
		for (int i = 1; i <= 6; i++) d = (d << 8) | me[i];
		for (int i = 0; i < 8; i++) {
			int code = (int)((d >> (42 - i * 6)) & 0x3F);
			char ch = AIS_CHARSET[code];
			ac->flight[i] = (ch == '#') ? ' ' : ch;
		}
		ac->flight[8] = 0;
		/* trim trailing spaces */
		for (int i = 7; i >= 0 && ac->flight[i] == ' '; i--) ac->flight[i] = 0;
		ac->have_flight = 1;
		emit_ac(ac, emit, user);
	} else if ((tc >= 9 && tc <= 18) || (tc >= 20 && tc <= 22)) {   /* airborne position */
		unsigned ac12 = ((me[1] & 0xFF) << 4) | ((me[2] & 0xF0) >> 4);
		int alt = alt_decode(ac12);
		if (alt) ac->alt = alt;
		int odd = (me[2] >> 2) & 1;
		unsigned lat = ((me[2] & 3) << 15) | (me[3] << 7) | (me[4] >> 1);
		unsigned lon = ((me[4] & 1) << 16) | (me[5] << 8) | me[6];
		if (odd) { ac->odd_lat = lat; ac->odd_lon = lon; ac->odd_t = t; ac->odd_valid = 1; }
		else { ac->even_lat = lat; ac->even_lon = lon; ac->even_t = t; ac->even_valid = 1; }
		if (ac->even_valid && ac->odd_valid && fabs(ac->even_t - ac->odd_t) < 10.0) {
			double la, lo;
			int last_odd = ac->odd_t >= ac->even_t;
			if (cpr_global(ac->even_lat, ac->even_lon, ac->odd_lat, ac->odd_lon, last_odd, &la, &lo)) {
				ac->lat = la; ac->lon = lo; ac->have_pos = 1;
			}
		}
		emit_ac(ac, emit, user);
	} else if (tc == 19) {                    /* airborne velocity */
		int st = me[0] & 7;
		if (st == 1 || st == 2) {             /* ground speed */
			int ew_sign = (me[1] >> 2) & 1, ew = ((me[1] & 3) << 8) | me[2];
			int ns_sign = (me[3] >> 7) & 1, ns = ((me[3] & 0x7F) << 3) | (me[4] >> 5);
			if (ew && ns) {
				double vx = (ew - 1) * (ew_sign ? -1 : 1);
				double vy = (ns - 1) * (ns_sign ? -1 : 1);
				if (st == 2) { vx *= 4; vy *= 4; }   /* supersonic */
				ac->gs = sqrt(vx * vx + vy * vy);
				double trk = atan2(vx, vy) * 180.0 / M_PI;
				if (trk < 0) trk += 360;
				ac->trk = trk;
				ac->have_vel = 1;
			}
		}
		emit_ac(ac, emit, user);
	}
}

/* Classic preamble test over 16 magnitude samples. */
static int preamble_ok(const uint16_t *m)
{
	if (!(m[0] > m[1] && m[1] < m[2] && m[2] > m[3] && m[3] < m[0] &&
	      m[4] < m[0] && m[5] < m[0] && m[6] < m[0] &&
	      m[7] > m[8] && m[8] < m[9] && m[9] > m[6]))
		return 0;
	/* the four high samples must clearly stand above the quiet samples */
	uint32_t high = m[0] + m[2] + m[7] + m[9];
	uint32_t low = m[1] + m[3] + m[4] + m[5] + m[6] + m[8] + m[11] + m[12] + m[13] + m[14];
	return high / 4 > low / 10;
}

void adsb_process(adsb *a, const unsigned char *iq, int len, adsb_emit emit, void *user)
{
	/* stitch the previous call's tail in front so a message across a buffer edge survives */
	int cap = (int)sizeof a->tail;
	static uint16_t magbuf[131072 + 4 * LONG_SAMP];
	/* Build a byte stream = tail + new, cap the new part to the mag window we can hold. */
	int newbytes = len;
	int maxnew = (int)(sizeof magbuf - LONG_SAMP) * 2;
	if (newbytes > maxnew) { iq += (newbytes - maxnew); newbytes = maxnew; }

	int total_bytes = a->ntail + newbytes;
	int nsamp = total_bytes / 2;
	/* magnitudes */
	int si = 0;
	for (int i = 0; i + 1 < a->ntail; i += 2)
		magbuf[si++] = a->mag[a->tail[i] * 256 + a->tail[i + 1]];
	/* if tail had an odd byte, pair it with the first new byte */
	int off = 0;
	if (a->ntail & 1) { magbuf[si++] = a->mag[a->tail[a->ntail - 1] * 256 + iq[0]]; off = 1; }
	for (int i = off; i + 1 < newbytes; i += 2)
		magbuf[si++] = a->mag[iq[i] * 256 + iq[i + 1]];
	nsamp = si;

	int last = nsamp - LONG_SAMP;
	unsigned char msg[14];
	for (int i = 0; i < last; i++) {
		const uint16_t *m = magbuf + i;
		if (!preamble_ok(m)) continue;
		const uint16_t *d = m + PREAMBLE;
		/* slice 112 bits */
		int bad = 0;
		memset(msg, 0, sizeof msg);
		for (int b = 0; b < LONG_BITS; b++) {
			uint16_t s0 = d[b * 2], s1 = d[b * 2 + 1];
			int bit;
			if (s0 == s1) { bad++; bit = 0; }
			else bit = s0 > s1 ? 1 : 0;
			if (bit) msg[b >> 3] |= 1 << (7 - (b & 7));
		}
		if (bad > 24) continue;
		int df = msg[0] >> 3;
		int bits = (df == 16 || df == 17 || df == 18 || df == 19 || df == 20 || df == 21 || df == 24) ? 112 : 56;
		if (bits == 56) {
			/* re-slice only 56 bits cleanly already done (first 7 bytes valid) */
		}
		decode_msg(a, msg, bits, emit, user);
		i += (bits * 2 + PREAMBLE) - 1;   /* skip past a consumed message */
	}

	/* Carry the last (one message) bytes so a frame straddling the buffer edge is still found
	   next call. The last `keep` bytes of the logical (tail ++ new) stream: almost always
	   entirely inside `new`, but combine the two sources for the rare short buffer. */
	int keep = LONG_SAMP * 2;
	if (keep > cap) keep = cap;
	if (keep > total_bytes) keep = total_bytes;
	int from_new = keep < newbytes ? keep : newbytes;
	int from_tail = keep - from_new;
	int w = 0;
	for (int i = a->ntail - from_tail; i < a->ntail; i++) a->tail[w++] = a->tail[i];
	memcpy(a->tail + w, iq + (newbytes - from_new), from_new);
	a->ntail = keep;
}
