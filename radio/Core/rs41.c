/*
 * rs41 - Vaisala RS41 radiosonde decoder (400-406 MHz). GPL-3.0-or-later
 *
 * Own implementation from the publicly documented frame format:
 *   - 2-FSK / GFSK, 4800 bit/s, bits sent LSB first, whole frame XOR-whitened with a 64-byte mask
 *   - frame: 8-byte header, 48 bytes Reed-Solomon parity, frame-type byte (0x0F = 320 bytes,
 *     0xF0 = 518 bytes), then blocks [id][len][data...][crc16 LE]; CRC-16/CCITT (0x1021, init
 *     0xFFFF) over the data bytes
 *   - blocks used: 0x79 status (frame counter, serial, battery), 0x7B GPS position (ECEF cm,
 *     ECEF velocity cm/s, satellites), 0x80 = encrypted (RS41-SGM) payload
 * The Reed-Solomon parity is not used for correction: every block carries its own CRC and only
 * CRC-valid blocks are reported.
 *
 * Input: complex baseband at fs (240 kHz in the app), sonde at DC (+-10 kHz tolerated).
 * Chain: /5 -> 48 kHz FIR (+-12 kHz), AFC from the FM discriminator mean, differential
 * detection over half a bit, moving average, zero-crossing DPLL at 10 samples/bit, header search on the bit stream
 * (both polarities, up to 4 bit errors in 64).
 */
#include "rs41.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>

typedef float complex cf;

#define DEC 5
#define NT 61
#define SPS 10.0
#define MAXF 518
#ifndef MA_N
#define MA_N 5
#endif
#ifndef HB
#define HB 5
#endif
#ifndef FC_HZ
#define FC_HZ 12000.0
#endif

static const uint8_t MASK[64] = {
	0x96, 0x83, 0x3E, 0x51, 0xB1, 0x49, 0x08, 0x98, 0x32, 0x05, 0x59, 0x0E, 0xF9, 0x44, 0xC6, 0x26,
	0x21, 0x60, 0xC2, 0xEA, 0x79, 0x5D, 0x6D, 0xA1, 0x54, 0x69, 0x47, 0x0C, 0xDC, 0xE8, 0x5C, 0xF1,
	0xF7, 0x76, 0x82, 0x7F, 0x07, 0x99, 0xA2, 0x2C, 0x93, 0x7C, 0x30, 0x63, 0xF5, 0x10, 0x2E, 0x61,
	0xD0, 0xBC, 0xB4, 0xB6, 0x06, 0xAA, 0xF4, 0x23, 0x78, 0x6E, 0x3B, 0xAE, 0xBF, 0x7B, 0x4C, 0xC1
};
/* header as transmitted (whitened): 86 35 F4 40 93 DF 1A 60 -> descrambled 10 B6 CA 11 22 96 12 F8.
   Bits arrive LSB first and are shifted in from the top, so after 64 bits the register holds the
   header bytes little-endian. */
static const uint64_t HDR = 0x601ADF9340F43586ull;

struct rs41 {
	double fs;
	uint32_t freq;
	float h[NT];
	cf buf[NT];
	int pos, cnt;
	cf prev;
	double nco;
	cf hb[16]; int hbp;
	double dc;
	float ma[MA_N]; int map; float masum;
	double ph; float last;
	uint64_t sr;
	int inv;                 /* polarity of the current frame */
	int infr, nbits, nbytes, flen;
	uint8_t cur;
	uint8_t frame[MAXF];
	unsigned frames, ok, bad;
	/* last decoded state, merged into each report */
	char serial[9];
	int fnum;
	double batt;
	int enc;
};

uint16_t rs41_crc16(const uint8_t *p, int n)
{
	uint16_t c = 0xFFFF;
	for (int i = 0; i < n; i++) {
		c ^= (uint16_t)p[i] << 8;
		for (int b = 0; b < 8; b++) c = c & 0x8000 ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
	}
	return c;
}

void rs41_scramble(uint8_t *f, int len)
{
	for (int i = 0; i < len; i++) f[i] ^= MASK[i % 64];
}

rs41 *rs41_new(uint32_t freq, double fs)
{
	rs41 *r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->fs = fs;
	r->freq = freq;
	/* windowed-sinc low-pass, cutoff 10 kHz at fs */
	double fc = FC_HZ / fs, sum = 0;
	for (int i = 0; i < NT; i++) {
		double m = i - (NT - 1) / 2.0;
		double s = m == 0 ? 2 * fc : sin(2 * M_PI * fc * m) / (M_PI * m);
		double w = 0.42 - 0.5 * cos(2 * M_PI * i / (NT - 1)) + 0.08 * cos(4 * M_PI * i / (NT - 1));
		r->h[i] = (float)(s * w);
		sum += s * w;
	}
	for (int i = 0; i < NT; i++) r->h[i] = (float)(r->h[i] / sum);
	r->fnum = -1;
	r->batt = -1;
	return r;
}

void rs41_free(rs41 *r) { free(r); }

void rs41_stats(const rs41 *r, unsigned *frames, unsigned *blocks_ok, unsigned *blocks_bad)
{
	if (frames) *frames = r->frames;
	if (blocks_ok) *blocks_ok = r->ok;
	if (blocks_bad) *blocks_bad = r->bad;
}

static void ecef_to_geo(double x, double y, double z, double *lat, double *lon, double *alt)
{
	const double a = 6378137.0, f = 1 / 298.257223563, b = a * (1 - f);
	const double e2 = 1 - (b * b) / (a * a), ep2 = (a * a) / (b * b) - 1;
	double p = sqrt(x * x + y * y), th = atan2(z * a, p * b);
	double la = atan2(z + ep2 * b * pow(sin(th), 3), p - e2 * a * pow(cos(th), 3));
	double N = a / sqrt(1 - e2 * sin(la) * sin(la));
	*lat = la * 180 / M_PI;
	*lon = atan2(y, x) * 180 / M_PI;
	*alt = p / cos(la) - N;
}

static int32_t i32le(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); }
static int16_t i16le(const uint8_t *p) { return (int16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8); }

static void frame_done(rs41 *r, rs41_emit emit, void *user)
{
	uint8_t *f = r->frame;
	int len = r->flen;
	rs41_scramble(f, len);
	r->frames++;
	int pos = 57, have_pos = 0, enc = 0;
	double lat = 0, lon = 0, alt = 0, hs = 0, vs = 0;
	int sats = -1;
	while (pos + 4 <= len) {
		int id = f[pos], bl = f[pos + 1];
		if (pos + 2 + bl + 2 > len) break;
		uint16_t crc = (uint16_t)(f[pos + 2 + bl] | f[pos + 3 + bl] << 8);
		const uint8_t *d = f + pos + 2;
		if (rs41_crc16(d, bl) != crc) { r->bad++; break; }   /* lengths after a bad block are unreliable */
		r->ok++;
		if (id == 0x79 && bl >= 11) {
			r->fnum = (uint16_t)(d[0] | d[1] << 8);
			int good = 1;
			for (int i = 0; i < 8; i++) if (d[2 + i] < 0x20 || d[2 + i] > 0x7E) good = 0;
			if (good) { memcpy(r->serial, d + 2, 8); r->serial[8] = 0; }
			r->batt = d[10] / 10.0;
		} else if (id == 0x7B && bl >= 19) {
			double x = i32le(d) / 100.0, y = i32le(d + 4) / 100.0, z = i32le(d + 8) / 100.0;
			double vx = i16le(d + 12) / 100.0, vy = i16le(d + 14) / 100.0, vz = i16le(d + 16) / 100.0;
			sats = d[18];
			if (x != 0 || y != 0 || z != 0) {
				ecef_to_geo(x, y, z, &lat, &lon, &alt);
				double la = lat * M_PI / 180, lo = lon * M_PI / 180;
				/* east / north / up components of the ECEF velocity */
				double ve = -sin(lo) * vx + cos(lo) * vy;
				double vn = -sin(la) * cos(lo) * vx - sin(la) * sin(lo) * vy + cos(la) * vz;
				vs = cos(la) * cos(lo) * vx + cos(la) * sin(lo) * vy + sin(la) * vz;
				hs = sqrt(ve * ve + vn * vn);
				have_pos = 1;
			}
		} else if (id == 0x80) {
			enc = 1;
		}
		pos += 2 + bl + 2;
	}
	r->enc = enc;
	if (!r->serial[0] && !have_pos) return;
	sdr_item it;
	memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_SONDE;
	uint32_t hsh = 2166136261u;
	for (int i = 0; r->serial[i]; i++) hsh = (hsh ^ (uint8_t)r->serial[i]) * 16777619u;
	it.id = hsh ? hsh : 1;
	snprintf(it.title, sizeof it.title, "%s", r->serial[0] ? r->serial : "RS41");
	if (have_pos) {
		it.flags |= 1;
		it.lat = lat; it.lon = lon;
		it.v1 = alt; it.v2 = hs; it.v3 = vs;
		snprintf(it.text, sizeof it.text, "RS41 %s, %.3f MHz: altitude %.0f m, %s %.1f m/s, speed %.0f km/h, %.5f %.5f, %d satellites%s",
			it.title, r->freq / 1e6, alt, vs >= 0 ? "climbing" : "descending", fabs(vs), hs * 3.6, lat, lon, sats,
			r->batt >= 0 ? "" : "");
		if (r->batt >= 0) {
			size_t n = strlen(it.text);
			snprintf(it.text + n, sizeof it.text - n, ", battery %.1f V", r->batt);
		}
	} else {
		snprintf(it.text, sizeof it.text, "RS41 %s, %.3f MHz: frame %d, %s", it.title, r->freq / 1e6, r->fnum,
			enc ? "encrypted (RS41-SGM)" : "no GPS fix yet");
	}
	emit(user, &it);
}

static void bit_in(rs41 *r, int bit, rs41_emit emit, void *user)
{
	if (r->infr) {
		if (r->inv) bit ^= 1;
		r->cur |= (uint8_t)(bit << r->nbits);
		if (++r->nbits == 8) {
			r->frame[r->nbytes++] = r->cur;
			r->cur = 0; r->nbits = 0;
			if (r->nbytes == 57) {   /* frame type known */
				uint8_t t = r->frame[56] ^ MASK[56];
				r->flen = t == 0xF0 ? 518 : 320;
			}
			if (r->nbytes >= r->flen) {
				r->infr = 0;
				frame_done(r, emit, user);
			}
		}
		return;
	}
	r->sr = (r->sr >> 1) | ((uint64_t)bit << 63);
	int d = __builtin_popcountll(r->sr ^ HDR), di = __builtin_popcountll(~r->sr ^ HDR);
	if (d <= 4 || di <= 4) {
		r->inv = di < d;
		for (int i = 0; i < 8; i++) r->frame[i] = (uint8_t)(HDR >> (8 * i));
		r->nbytes = 8; r->nbits = 0; r->cur = 0; r->flen = 320;
		r->infr = 1;
	}
}

void rs41_sample(rs41 *r, float complex z, rs41_emit emit, void *user)
{
	r->buf[r->pos] = z;
	r->pos = (r->pos + 1) % NT;
	if (++r->cnt < DEC) return;
	r->cnt = 0;
	cf y = 0;
	for (int i = 0; i < NT; i++) y += r->buf[(r->pos + i) % NT] * r->h[i];
	/* frequency offset (AFC): slow average of the FM discriminator over the balanced, whitened data */
	float f = cargf(y * conjf(r->prev)) * (float)(r->fs / DEC / (2 * M_PI));
	r->prev = y;
	r->dc += (f - r->dc) * (1.0 / (0.3 * r->fs / DEC));
	r->nco -= 2 * M_PI * r->dc / (r->fs / DEC);
	if (r->nco < -M_PI) r->nco += 2 * M_PI;
	if (r->nco > M_PI) r->nco -= 2 * M_PI;
	cf yd = y * ((float)cos(r->nco) + I * (float)sin(r->nco));
	/* differential detection over half a bit: modulation index 1 -> +-90 degrees per half bit. Much
	   less click noise near threshold than summing the instantaneous discriminator. */
	cf old = r->hb[r->hbp];
	r->hb[r->hbp] = yd;
	r->hbp = (r->hbp + 1) % HB;
	float v = cimagf(yd * conjf(old)) / (cabsf(yd) * cabsf(old) + 1e-12f);
	r->masum += v - r->ma[r->map];
	r->ma[r->map] = v;
	r->map = (r->map + 1) % MA_N;
	v = r->masum;
	/* zero-crossing DPLL: crossings belong half way between sampling instants */
	if ((v > 0) != (r->last > 0)) r->ph -= 0.2 * (r->ph - SPS / 2);
	r->last = v;
	r->ph += 1;
	if (r->ph >= SPS) {
		r->ph -= SPS;
		bit_in(r, v > 0, emit, user);
	}
}
