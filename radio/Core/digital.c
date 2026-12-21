/*
 * digital - narrowband digital decoders (POCSAG, FLEX, AIS, APRS, ACARS, ISM). GPL-3.0-or-later
 *
 * Input: complex baseband at DIG_FS = 240 kHz, centred on the tuned frequency.
 *   POCSAG : channel at DC. /10 -> 24 kHz, FM discriminator, adaptive 512/1200/2400
 *            baud slicer, POCSAG batch framing with BCH(31,21) check + 1-bit correction.
 *   AIS    : two channels at +/-25 kHz (161.975 / 162.025 MHz). /5 -> 48 kHz each,
 *            FM discriminator, NRZI, HDLC de-framing + CRC-16, message parsing.
 */
#include "digital.h"
#include "ism.h"
#include "ism433.h"
#include "pager_flex.h"
#include "tetra.h"
#include "dmr.h"
#include "rs41.h"
#include "tetraaudio.h"
#include "tetravoice_cfg.h"
#include "lrpt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

typedef float complex cf;

/* ------------------------- complex decimating FIR ------------------------- */

#define FIR_MAX 96

typedef struct {
	int taps, dec, pos, cnt;
	float h[FIR_MAX];
	cf buf[FIR_MAX];
} cfir;

static void cfir_init(cfir *f, int taps, int dec, float cutoff)
{
	if (taps > FIR_MAX) taps = FIR_MAX;
	f->taps = taps; f->dec = dec; f->pos = 0; f->cnt = 0;
	memset(f->buf, 0, sizeof(f->buf));
	double sum = 0;
	for (int i = 0; i < taps; i++) {
		double n = i - (taps - 1) / 2.0;
		double s = (n == 0) ? 2 * M_PI * cutoff
		                    : sin(2 * M_PI * cutoff * n) / n;
		double w = 0.54 - 0.46 * cos(2 * M_PI * i / (taps - 1)); /* Hamming */
		f->h[i] = (float)(s * w);
		sum += f->h[i];
	}
	for (int i = 0; i < taps; i++) f->h[i] /= (float)sum;
}

/* push one input sample; when a decimated output is ready, store it and return 1 */
static int cfir_push(cfir *f, cf x, cf *out)
{
	f->buf[f->pos] = x;
	int ready = 0;
	if (++f->cnt >= f->dec) {
		f->cnt = 0;
		cf acc = 0;
		int p = f->pos;
		for (int k = 0; k < f->taps; k++) {
			acc += f->h[k] * f->buf[p];
			p = p ? p - 1 : f->taps - 1;
		}
		*out = acc;
		ready = 1;
	}
	f->pos = (f->pos + 1) % f->taps;
	return ready;
}

static float discrim(cf z, cf *prev)
{
	cf d = z * conjf(*prev);
	*prev = z;
	return atan2f(cimagf(d), crealf(d));
}

/* moving average (post-detection data filter) */
#define MAV_MAX 32
typedef struct { int n, pos; float sum, r[MAV_MAX]; } mavg;

static void mavg_init(mavg *m, int n) { memset(m, 0, sizeof *m); m->n = n < 1 ? 1 : n > MAV_MAX ? MAV_MAX : n; }

static float mavg_push(mavg *m, float x)
{
	m->sum += x - m->r[m->pos];
	m->r[m->pos] = x;
	if (++m->pos == m->n) m->pos = 0;
	return m->sum / m->n;
}

/* ------------------------------- POCSAG -------------------------------- */

#define POC_SYNC 0x7CD215D8u
#define POC_IDLE 0x7A89C197u
#define POC_MSGBITS 4096

typedef struct {
	mavg mf;                 /* data filter, ~half a bit */
	/* bit slicer */
	float mid;
	double sps, acc;
	int lastsign;
	/* framer */
	uint32_t sr;
	int in_batch, bitcount, cwcount, inv;
	/* message assembly */
	int active, func;
	uint32_t capcode;
	int msgn;
	uint8_t msg[POC_MSGBITS];
} pocsag;

/* even parity over 32 bits */
static int parity32(uint32_t x) { return __builtin_parity(x); }

/* BCH(31,21) remainder of the top 31 bits (generator 0x769) */
static uint32_t bch_rem(uint32_t cw)
{
	uint32_t c = cw >> 1;                 /* drop parity bit */
	for (int b = 30; b >= 10; b--)
		if (c & (1u << b)) c ^= (0x769u << (b - 10));
	return c & 0x3ff;
}

/* accept/repair a codeword; returns 1 if valid (cw corrected in place) */
static int bch_fix(uint32_t *cw)
{
	if (bch_rem(*cw) == 0 && parity32(*cw) == 0) return 1;
	for (int b = 0; b < 32; b++) {          /* try single-bit correction */
		uint32_t t = *cw ^ (1u << b);
		if (bch_rem(t) == 0 && parity32(t) == 0) { *cw = t; return 1; }
	}
	return 0;
}

static int popcnt32(uint32_t x) { return __builtin_popcount(x); }

static const char POC_NUM[16] = { '0','1','2','3','4','5','6','7','8','9','*','U',' ','-',')','(' };

static void poc_flush(pocsag *p, uint32_t freq, dig_emit emit, void *user)
{
	if (!p->active) return;
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_PAGER;
	it.id = p->capcode;
	it.v1 = (double)freq;
	snprintf(it.title, sizeof it.title, "%u/%d", p->capcode, p->func);

	if (p->msgn >= 7 && p->func == 3) {            /* alphanumeric: 7-bit, LSB first */
		int o = 0;
		for (int i = 0; i + 7 <= p->msgn && o < (int)sizeof(it.text) - 1; i += 7) {
			int ch = 0;
			for (int k = 0; k < 7; k++) ch |= p->msg[i + k] << k;
			if (ch >= 32 && ch < 127) it.text[o++] = (char)ch;
		}
		it.text[o] = 0;
	} else if (p->msgn >= 4) {                      /* numeric: 4-bit BCD, LSB first */
		int o = 0;
		for (int i = 0; i + 4 <= p->msgn && o < (int)sizeof(it.text) - 1; i += 4) {
			int v = 0;
			for (int k = 0; k < 4; k++) v |= p->msg[i + k] << k;
			it.text[o++] = POC_NUM[v & 0xf];
		}
		it.text[o] = 0;
	} else {
		snprintf(it.text, sizeof it.text, "(tone)");
	}
	emit(user, &it);
	p->active = 0;
	p->msgn = 0;
}

static void poc_codeword(pocsag *p, uint32_t cw, uint32_t freq, dig_emit emit, void *user)
{
	if (p->inv) cw = ~cw;
	if (cw == POC_IDLE) { poc_flush(p, freq, emit, user); return; }
	if (!bch_fix(&cw)) return;                       /* unrecoverable: skip */
	int frame = p->cwcount / 2;
	if (cw & 0x80000000u) {                           /* message codeword */
		if (p->active) {
			for (int b = 30; b >= 11 && p->msgn < POC_MSGBITS; b--)
				p->msg[p->msgn++] = (cw >> b) & 1;
		}
	} else {                                          /* address codeword */
		poc_flush(p, freq, emit, user);
		uint32_t addr18 = (cw >> 13) & 0x3FFFF;
		p->func = (cw >> 11) & 3;
		p->capcode = (addr18 << 3) | (uint32_t)frame;
		p->active = 1;
		p->msgn = 0;
	}
}

static void poc_bit(pocsag *p, int bit, uint32_t freq, dig_emit emit, void *user)
{
	if (!p->in_batch) {
		p->sr = (p->sr << 1) | (uint32_t)bit;
		if (popcnt32(p->sr ^ POC_SYNC) <= 2) { p->in_batch = 1; p->inv = 0; p->bitcount = 0; p->cwcount = 0; }
		else if (popcnt32(p->sr ^ ~POC_SYNC) <= 2) { p->in_batch = 1; p->inv = 1; p->bitcount = 0; p->cwcount = 0; }
		return;
	}
	p->sr = (p->sr << 1) | (uint32_t)bit;
	if (++p->bitcount == 32) {
		p->bitcount = 0;
		poc_codeword(p, p->sr, freq, emit, user);
		if (++p->cwcount == 16) { poc_flush(p, freq, emit, user); p->in_batch = 0; }
	}
}

static void poc_sample(pocsag *p, float f, uint32_t freq, dig_emit emit, void *user)
{
	f = mavg_push(&p->mf, f);
	p->mid += (f - p->mid) * 0.0004f;
	float c = f - p->mid;
	int sign = c > 0;
	p->acc -= 1.0;
	if (sign != p->lastsign) {
		p->acc = p->sps * 0.5;                        /* resync: sample mid-bit after an edge */
	} else if (p->acc <= 0.0) {
		poc_bit(p, c > 0 ? 1 : 0, freq, emit, user);
		p->acc += p->sps;
	}
	p->lastsign = sign;
}

/* ------------------------- shared building blocks ------------------------- */

/* Bit clock: free-running at sps samples/bit; every sign change gently pulls the sampling
   phase so that edges fall half-way between samples (a first-order DPLL; a hard re-sync on
   every edge is thrown off by noise spikes). */
#define PLL_GAIN 0.25
typedef struct { double sps, acc; int last; } slicer;

static void slicer_init(slicer *s, double sps) { s->sps = sps; s->acc = sps * 0.5; s->last = 0; }

/* returns the sampled bit (0/1) or -1 when no bit is due on this sample */
static int slicer_push(slicer *s, float v)
{
	int sign = v > 0, out = -1;
	s->acc -= 1.0;
	if (s->acc <= 0.0) { out = sign; s->acc += s->sps; }
	if (sign != s->last) s->acc += (s->sps * 0.5 - s->acc) * PLL_GAIN;
	s->last = sign;
	return out;
}

/* NRZI: no line change = 1, change = 0. Returns -1 on the very first bit. */
typedef struct { int last, have; } nrzi;

static int nrzi_dec(nrzi *z, int line)
{
	if (!z->have) { z->have = 1; z->last = line; return -1; }
	int d = line == z->last;
	z->last = line;
	return d;
}

/* Two-tone detector (AFSK / ACARS MSK): sliding one-bit correlation against both tones.
   Output > 0 when tone 1 dominates. */
#define TD_MAX 64
typedef struct {
	int n, pos;
	double w1, w2, p1, p2;
	double complex r1[TD_MAX], r2[TD_MAX], s1, s2;
} tonedet;

static void td_init(tonedet *t, int n, double f1, double f2, double fs)
{
	memset(t, 0, sizeof *t);
	t->n = n > TD_MAX ? TD_MAX : n;
	t->w1 = 2 * M_PI * f1 / fs;
	t->w2 = 2 * M_PI * f2 / fs;
}

static float td_push(tonedet *t, float x)
{
	double complex a = x * (cos(t->p1) - I * sin(t->p1));
	double complex b = x * (cos(t->p2) - I * sin(t->p2));
	t->p1 += t->w1; if (t->p1 > M_PI) t->p1 -= 2 * M_PI;
	t->p2 += t->w2; if (t->p2 > M_PI) t->p2 -= 2 * M_PI;
	t->s1 += a - t->r1[t->pos]; t->r1[t->pos] = a;
	t->s2 += b - t->r2[t->pos]; t->r2[t->pos] = b;
	if (++t->pos == t->n) t->pos = 0;
	return (float)(creal(t->s1 * conj(t->s1)) - creal(t->s2 * conj(t->s2)));
}

/* HDLC deframer (AIS, AX.25). Raw bits are buffered between flags, then destuffed and
   FCS-checked; this avoids treating the closing flag's ones as an abort. Bytes are
   assembled LSB first, as transmitted. */
#define HDLC_MAX 3000
typedef struct {
	uint32_t hist;
	int rawn;
	uint8_t raw[HDLC_MAX];
	uint8_t bytes[HDLC_MAX / 8];
} hdlc;

static int hdlc_frame(hdlc *h, int n)
{
	static uint8_t bits[HDLC_MAX];
	int nb = 0, ones = 0;
	for (int i = 0; i < n; i++) {
		int b = h->raw[i];
		if (ones == 5 && b == 0) { ones = 0; continue; }   /* stuffed zero */
		bits[nb++] = (uint8_t)b;
		ones = b ? ones + 1 : 0;
	}
	if (nb % 8 || nb < 32) return 0;
	uint16_t crc = 0xffff;                    /* CRC-16 poly 0x8408, residue 0xf0b8 */
	for (int i = 0; i < nb; i++) {
		int t = (crc ^ bits[i]) & 1;
		crc >>= 1;
		if (t) crc ^= 0x8408;
	}
	if (crc != 0xf0b8) return 0;
	int nbytes = nb / 8 - 2;                  /* strip FCS */
	for (int k = 0; k < nbytes; k++) {
		uint8_t v = 0;
		for (int i = 0; i < 8; i++) v |= (uint8_t)(bits[8 * k + i] << i);
		h->bytes[k] = v;
	}
	return nbytes;
}

/* feed one data (NRZI-decoded) bit; returns payload byte count of a good frame, else 0 */
static int hdlc_bit(hdlc *h, int bit)
{
	h->hist = ((h->hist << 1) | (uint32_t)bit) & 0xff;
	if (h->hist == 0x7e) {
		int n = h->rawn - 7;                  /* the flag's first 7 bits were buffered */
		h->rawn = 0;
		return n >= 32 ? hdlc_frame(h, n) : 0;
	}
	if (h->rawn < HDLC_MAX) h->raw[h->rawn++] = (uint8_t)bit;
	else h->rawn = 0;
	return 0;
}

/* read a big-endian field from bytes (AIS fields are MSB first within each byte) */
static uint32_t getbits(const uint8_t *b, int nbits, int start, int len)
{
	uint32_t v = 0;
	for (int i = 0; i < len; i++) {
		int p = start + i;
		int bit = p < nbits ? (b[p >> 3] >> (7 - (p & 7))) & 1 : 0;
		v = (v << 1) | (uint32_t)bit;
	}
	return v;
}

static int32_t getsigned(const uint8_t *b, int nbits, int start, int len)
{
	uint32_t v = getbits(b, nbits, start, len);
	if (v & (1u << (len - 1))) return (int32_t)(v - (1u << len));
	return (int32_t)v;
}

static void printable(char *dst, int dstsz, const uint8_t *src, int n)
{
	int o = 0;
	for (int i = 0; i < n && o < dstsz - 1; i++) {
		int c = src[i] & 0x7f;
		dst[o++] = (c >= 32 && c < 127) ? (char)c : (c == '\r' || c == '\n') ? ' ' : '.';
	}
	dst[o] = 0;
}

/* ------------------------------- AIS ----------------------------------- */

typedef struct {
	double phase, step;
	cfir fir, ch;            /* decimator, then a sharp channel filter at 48 kHz */
	cf prev;
	float dc;                /* discriminator DC = tuner frequency offset */
	mavg mf;
	slicer sl;
	nrzi nz;
	hdlc h;
} aischan;

static void ais_text(const uint8_t *b, int nbits, int start, int chars, char *out, int outsz)
{
	int o = 0;
	for (int i = 0; i < chars && o < outsz - 1; i++) {
		int v = getbits(b, nbits, start + i * 6, 6);
		out[o++] = (v < 32) ? (char)(v + 64) : (char)v;
	}
	out[o] = 0;
	while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '@')) out[--o] = 0;
}

static void ais_deliver(const uint8_t *b, int nbytes, dig_emit emit, void *user)
{
	int n = nbytes * 8;
	if (n < 38) return;
	int type = getbits(b, n, 0, 6);
	uint32_t mmsi = getbits(b, n, 8, 30);
	if (mmsi == 0) return;

	sdr_item it; memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_SHIP;
	it.id = mmsi;
	double lat = 0, lon = 0, sog = -1, cog = -1, hdg = -1;
	int haspos = 0;
	char name[24] = "";
	int lonpos = 0, latpos = 0;

	if (type == 1 || type == 2 || type == 3) {
		sog = getbits(b, n, 50, 10) / 10.0; lonpos = 61; latpos = 89;
		cog = getbits(b, n, 116, 12) / 10.0; hdg = getbits(b, n, 128, 9);
	} else if (type == 18) {
		sog = getbits(b, n, 46, 10) / 10.0; lonpos = 57; latpos = 85;
		cog = getbits(b, n, 112, 12) / 10.0; hdg = getbits(b, n, 124, 9);
	} else if (type == 5) {
		ais_text(b, n, 112, 20, name, sizeof name);
	} else if (type == 24) {
		if (getbits(b, n, 38, 2) == 0) ais_text(b, n, 40, 20, name, sizeof name);
		else return;
	} else {
		return;
	}
	if (lonpos) {
		int32_t ilon = getsigned(b, n, lonpos, 28), ilat = getsigned(b, n, latpos, 27);
		lon = ilon / 600000.0; lat = ilat / 600000.0;
		haspos = fabs(lat) <= 90 && fabs(lon) <= 180;   /* 91 / 181 = not available */
		if (sog >= 102.3) sog = -1;
		if (cog >= 360) cog = -1;
		if (hdg >= 360) hdg = -1;
	}
	if (name[0]) snprintf(it.title, sizeof it.title, "%s", name);
	if (haspos) {
		it.flags |= 1; it.lat = lat; it.lon = lon;
		snprintf(it.text, sizeof it.text, "MMSI %u  %.4f,%.4f  %.1f kn  COG %.0f",
		         mmsi, lat, lon, sog < 0 ? 0 : sog, cog < 0 ? 0 : cog);
	} else if (name[0]) {
		snprintf(it.text, sizeof it.text, "MMSI %u  \"%s\"", mmsi, name);
	} else {
		snprintf(it.text, sizeof it.text, "MMSI %u  (type %d)", mmsi, type);
	}
	it.v1 = sog; it.v2 = cog; it.v3 = hdg;
	emit(user, &it);
}

static void ais_sample(aischan *a, float f, dig_emit emit, void *user)
{
#ifndef AIS_DC_A
#define AIS_DC_A (1.0f / 256)   /* slower than any data run, settles within ~1 burst */
#endif
	a->dc += (f - a->dc) * AIS_DC_A;
	int line = slicer_push(&a->sl, mavg_push(&a->mf, f - a->dc));
	if (line < 0) return;
	int d = nrzi_dec(&a->nz, line);
	if (d < 0) return;
	int nb = hdlc_bit(&a->h, d);
	if (nb > 0) ais_deliver(a->h.bytes, nb, emit, user);
}

/* ------------------------------- APRS ---------------------------------- */
/* 144.800 MHz (EU) NFM, Bell 202 AFSK 1200 baud (mark 1200 Hz, space 2200 Hz), AX.25 UI. */

typedef struct {
	cfir fir, ch;
	cf prev;
	tonedet td;
	slicer sl;
	nrzi nz;
	hdlc h;
} aprs;

/* one 7-byte AX.25 address; returns 1 if it is the last address */
static int ax25_call(const uint8_t *p, char *out, int *ok)
{
	int o = 0;
	for (int i = 0; i < 6; i++) {
		char c = (char)((p[i] >> 1) & 0x7f);
		if (c == ' ') continue;
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) *ok = 0;
		out[o++] = c;
	}
	int ssid = (p[6] >> 1) & 0xf;
	if (ssid) o += snprintf(out + o, 4, "-%d", ssid);
	out[o] = 0;
	if (o == 0) *ok = 0;
	return p[6] & 1;
}

/* uncompressed APRS position "DDMM.mmN/DDDMM.mmE" */
static int aprs_pos(const char *s, double *lat, double *lon)
{
	if (strlen(s) < 19) return 0;
	int dlat, dlon; double mlat, mlon; char ns, ew;
	if (sscanf(s, "%2d%5lf%c", &dlat, &mlat, &ns) != 3) return 0;
	if (sscanf(s + 9, "%3d%5lf%c", &dlon, &mlon, &ew) != 3) return 0;
	if ((ns != 'N' && ns != 'S') || (ew != 'E' && ew != 'W')) return 0;
	*lat = (dlat + mlat / 60.0) * (ns == 'S' ? -1 : 1);
	*lon = (dlon + mlon / 60.0) * (ew == 'W' ? -1 : 1);
	return fabs(*lat) <= 90 && fabs(*lon) <= 180;
}

static void ax25_deliver(const uint8_t *b, int n, uint32_t freq, dig_emit emit, void *user)
{
	if (n < 16) return;
	char dst[16], src[16], dg[16], path[96] = "";
	int ok = 1, pl = 0;
	int last = ax25_call(b, dst, &ok);
	if (last) return;
	last = ax25_call(b + 7, src, &ok);
	int p = 14;
	while (!last && p + 7 <= n) {
		last = ax25_call(b + p, dg, &ok);
		if (pl < (int)sizeof path - 20) pl += snprintf(path + pl, sizeof path - pl, ",%s%s", dg, (b[p + 6] & 0x80) ? "*" : "");
		p += 7;
	}
	if (!last || !ok || p + 2 > n) return;
	if (b[p] != 0x03) return;                  /* UI frames only */
	p += 2;                                    /* control + PID */
	char info[160];
	printable(info, sizeof info, b + p, n - p);

	sdr_item it; memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_LOG;
	it.id = 0;
	it.v1 = (double)freq;
	snprintf(it.title, sizeof it.title, "%s", src);
	snprintf(it.text, sizeof it.text, "%s>%s%s:%s", src, dst, path, info);
	/* position: '!' or '=' then position; '/' or '@' then 7-char timestamp */
	const char *ps = NULL;
	if (info[0] == '!' || info[0] == '=') ps = info + 1;
	else if ((info[0] == '/' || info[0] == '@') && strlen(info) > 8) ps = info + 8;
	if (ps && aprs_pos(ps, &it.lat, &it.lon)) it.flags |= 1;
	emit(user, &it);
}

static void aprs_sample(aprs *a, float f, uint32_t freq, dig_emit emit, void *user)
{
	int line = slicer_push(&a->sl, td_push(&a->td, f));
	if (line < 0) return;
	int d = nrzi_dec(&a->nz, line);
	if (d < 0) return;
	int nb = hdlc_bit(&a->h, d);
	if (nb > 0) ax25_deliver(a->h.bytes, nb, freq, emit, user);
}

/* ------------------------------- ACARS --------------------------------- */
/* VHF AM, MSK 2400 bit/s (1200 / 2400 Hz), 7-bit ASCII + odd parity, LSB first.
   Block: SYN SYN SOH mode addr(7) ack label(2) blk [STX text] ETX|ETB BCS(2) DEL.
   The bit mapping (tone or tone change) is decoded on four paths at once; the one that
   produces a parity/BCS-valid block wins. */

typedef struct {
	uint16_t sr;
	int state, bitc, n, perr, bcs;
	uint8_t cur;
	uint8_t buf[260];
} acpath;

typedef struct {
	cfir fir, ch;
	float dc;
	tonedet td;
	slicer sl;
	int prev, have;
	acpath p[4];
} acars;

static uint16_t acars_crc(const uint8_t *b, int n)
{
	uint16_t crc = 0;
	for (int i = 0; i < n; i++) {
		crc ^= b[i];
		for (int k = 0; k < 8; k++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
	}
	return crc;
}

static void ac_finish(acpath *p, uint32_t freq, dig_emit emit, void *user)
{
	int n = p->n;
	if (n < 15) return;
	int crcok = acars_crc(p->buf, n) == 0;
	if (!crcok && p->perr) return;
	const uint8_t *b = p->buf;
	char reg[8], label[3], text[160] = "", flight[8] = "";
	printable(reg, sizeof reg, b + 1, 7);
	char *r = reg; while (*r == '.') r++;
	printable(label, sizeof label, b + 9, 2);
	int blk = b[11] & 0x7f;
	int end = n - 3;                           /* ETX/ETB position */
	if ((b[12] & 0x7f) == 0x02 && end > 13) {
		const uint8_t *t = b + 13;
		int tl = end - 13;
		if (blk >= '0' && blk <= '9' && tl >= 10) {   /* downlink: msg no (4) + flight (6) */
			printable(flight, sizeof flight, t + 4, 6);
			printable(text, sizeof text, t + 10, tl - 10);
		} else {
			printable(text, sizeof text, t, tl);
		}
	}
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_LOG;
	it.v1 = (double)freq;
	snprintf(it.title, sizeof it.title, "%s", r);
	snprintf(it.text, sizeof it.text, "%s%s%s label %s%s%s%s", r,
	         flight[0] ? " " : "", flight, label, text[0] ? ": " : "", text, crcok ? "" : " [BCS?]");
	emit(user, &it);
}

static void ac_char(acpath *p, uint8_t c, uint32_t freq, dig_emit emit, void *user)
{
	int par = __builtin_popcount(c) & 1;       /* odd parity -> 1 */
	switch (p->state) {
	case 1:                                     /* after SYN SYN: expect SOH */
		if (c == 0x01) { p->state = 2; p->n = 0; p->perr = 0; }
		else if (c != 0x16) { p->state = 0; p->sr = 0; }
		break;
	case 2:
		if (!par) p->perr++;
		if (p->perr > 3 || p->n >= 250) { p->state = 0; p->sr = 0; break; }
		p->buf[p->n++] = c;
		if ((c & 0x7f) == 0x03 || (c & 0x7f) == 0x17) { p->state = 3; p->bcs = 0; }
		break;
	case 3:                                     /* two BCS bytes */
		p->buf[p->n++] = c;
		if (++p->bcs == 2) { ac_finish(p, freq, emit, user); p->state = 0; p->sr = 0; }
		break;
	}
}

static void ac_bit(acpath *p, int bit, uint32_t freq, dig_emit emit, void *user)
{
	if (p->state == 0) {
		p->sr = (uint16_t)((p->sr >> 1) | (bit << 15));
		if (p->sr == 0x1616) { p->state = 1; p->bitc = 0; p->cur = 0; }
		return;
	}
	p->cur |= (uint8_t)(bit << p->bitc);
	if (++p->bitc < 8) return;
	uint8_t c = p->cur;
	p->cur = 0; p->bitc = 0;
	ac_char(p, c, freq, emit, user);
}

static void acars_sample(acars *a, cf y, uint32_t freq, dig_emit emit, void *user)
{
	/* envelope detection: immune to the tuner's frequency offset (a carrier PLL was tried:
	   no gain at 0 Hz offset and it failed to pull in at a realistic +900 Hz) */
	float env = cabsf(y);
	a->dc += (env - a->dc) * 0.002f;
	int line = slicer_push(&a->sl, td_push(&a->td, env - a->dc));   /* 1 = 1200 Hz */
	if (line < 0) return;
	ac_bit(&a->p[0], line, freq, emit, user);
	ac_bit(&a->p[1], !line, freq, emit, user);
	if (a->have) {
		ac_bit(&a->p[2], line == a->prev, freq, emit, user);
		ac_bit(&a->p[3], line != a->prev, freq, emit, user);
	}
	a->prev = line; a->have = 1;
}

/* ------------------------------ dispatch ------------------------------- */

struct digital {
	int mode;
	uint32_t freq;
	cfir pfir, pch;            /* POCSAG decimator + channel filter */
	cf pprev;
	pocsag poc[3];             /* 512 / 1200 / 2400 baud in parallel */
	flexdec *flex;             /* FLEX on the same channel */
	aischan ais[2];
	aprs ap;
	acars ac;
	ism *ism;                  /* own pulse analyser: reports devices rtl_433 does not know */
	ism433 *r433;              /* rtl_433 device decoders */
	sdr_item ism_pend;         /* own "Unknown" report held back until rtl_433 had its turn */
	int ism_pending;
	unsigned ism_pend_ev;
	long ism_pend_age;
	dig_emit ism_emit;
	void *ism_user;
	tetra *tetra;
	tetra_audio *ta;         /* TETRA TCH/S -> PCM (OpenACELP) */
	dig_audio_cb acb;        /* host audio sink */
	void *auser;
	lrpt *lrpt;
	dmr *dmr;
	rs41 *rs41;
};

#ifdef TETRA_VOICE
/* tetra_audio PCM cb -> forward to the host audio sink (8 kHz mono).
 * Only built when the OpenACELP codec (tetraaudio.c/tetravoice.c) is in the target. */
static void dig_tetra_pcm(void *user, const int16_t *pcm, int n)
{
	digital *d = user;
	if (d && d->acb) d->acb(d->auser, pcm, n, 8000);
}
#endif

/* DMR clear speech (mbelib) -> host audio sink, 8 kHz mono */
static void dig_dmr_pcm(void *user, const int16_t *pcm, int n)
{
	digital *d = user;
	if (d && d->acb) d->acb(d->auser, pcm, n, 8000);
}

digital *dig_new(int mode, uint32_t freq)
{
	digital *d = calloc(1, sizeof *d);
	if (!d) return NULL;
	d->mode = mode;
	d->freq = freq;
	switch (mode) {
	case SDR_POCSAG: {
		static const double baud[3] = { 512, 1200, 2400 };
		cfir_init(&d->pfir, 80, 10, 8000.0f / DIG_FS);      /* -> 24 kHz */
		cfir_init(&d->pch, 63, 1, 6500.0f / 24000);          /* +/-4.5 kHz FSK, Carson ~ +/-6 kHz */
		for (int i = 0; i < 3; i++) {
			d->poc[i].sps = 24000.0 / baud[i];
			mavg_init(&d->poc[i].mf, (int)(d->poc[i].sps / 2));
		}
		d->flex = flex_new(24000.0);
		break;
	}
	case SDR_AIS: {
		static const double offs[2] = { -25000.0, +25000.0 };
		for (int i = 0; i < 2; i++) {
			d->ais[i].step = -2.0 * M_PI * offs[i] / DIG_FS;
			cfir_init(&d->ais[i].fir, 60, 5, 12000.0f / DIG_FS); /* -> 48 kHz */
			cfir_init(&d->ais[i].ch, 63, 1, 7000.0f / 48000);     /* GMSK BT 0.4, 9600 bd */
			mavg_init(&d->ais[i].mf, 3);
			slicer_init(&d->ais[i].sl, 48000.0 / 9600.0);
		}
		break;
	}
	case SDR_APRS:
		cfir_init(&d->ap.fir, 80, 10, 9000.0f / DIG_FS);      /* -> 24 kHz */
		cfir_init(&d->ap.ch, 63, 1, 6000.0f / 24000);          /* 3 kHz dev + 2.2 kHz audio */
		td_init(&d->ap.td, 20, 1200, 2200, 24000);
		slicer_init(&d->ap.sl, 24000.0 / 1200.0);
		break;
	case SDR_TETRA:
		d->tetra = tetra_new(freq, DIG_FS);
#ifdef TETRA_VOICE
		d->ta = tetra_audio_new();
		if (d->ta) {
			tetra_audio_set_cb(d->ta, dig_tetra_pcm, d);
			tetra_set_voice_cb(d->tetra, tetra_audio_frames, d->ta);
		}
#endif
		break;
	case SDR_LRPT:
		d->lrpt = lrpt_new(freq, DIG_FS);
		break;
	case SDR_DMR:
		d->dmr = dmr_new(freq, DIG_FS);
		if (d->dmr) dmr_set_pcm_cb(d->dmr, dig_dmr_pcm, d);
		break;
	case SDR_SONDE:
		d->rs41 = rs41_new(freq, DIG_FS);
		break;
	case SDR_ISM:
		d->ism = ism_new(freq);
		d->r433 = ism433_new(freq, DIG_FS);
		break;
	case SDR_ACARS:
		cfir_init(&d->ac.fir, 80, 10, 8000.0f / DIG_FS);      /* -> 24 kHz */
		cfir_init(&d->ac.ch, 63, 1, 3600.0f / 24000);          /* AM DSB, audio up to 2.4 kHz */
		td_init(&d->ac.td, 10, 1200, 2400, 24000);
		slicer_init(&d->ac.sl, 24000.0 / 2400.0);
		break;
	}
	return d;
}

/* Own ISM analyser output: with rtl_433 present only its "Unknown" reports are kept (its
 * own protocol decodes duplicate rtl_433's), and only if rtl_433 decoded nothing meanwhile. */
static void own_ism_emit(void *user, const sdr_item *it)
{
	digital *d = user;
	if (!d->r433) { d->ism_emit(d->ism_user, it); return; }
	if (strcmp(it->title, "Unknown")) return;
	if (d->ism_pending || ism433_since_last(d->r433) < 2) return;   /* rtl_433 just decoded this burst */
	d->ism_pend = *it;
	d->ism_pending = 1;
	d->ism_pend_age = 0;
	d->ism_pend_ev = ism433_events(d->r433);
}

void dig_free(digital *d)
{
	if (!d) return;
	if (d->ism) ism_free(d->ism);
	if (d->r433) ism433_free(d->r433);
	if (d->tetra) tetra_free(d->tetra);
#ifdef TETRA_VOICE
	if (d->ta) tetra_audio_free(d->ta);
#endif
	if (d->lrpt) lrpt_free(d->lrpt);
	if (d->dmr) dmr_free(d->dmr);
	if (d->rs41) rs41_free(d->rs41);
	if (d->flex) flex_free(d->flex);
	free(d);
}
void dig_set_freq(digital *d, uint32_t freq) { d->freq = freq; }
void dig_set_audio_cb(digital *d, dig_audio_cb cb, void *user) { if (d) { d->acb = cb; d->auser = user; } }

void dig_process(digital *d, const float *iq, int n, dig_emit emit, void *user)
{
	for (int i = 0; i < n; i++) {
		cf x = iq[2 * i] + I * iq[2 * i + 1];
		cf y;
		switch (d->mode) {
		case SDR_POCSAG:
			if (cfir_push(&d->pfir, x, &y) && cfir_push(&d->pch, y, &y)) {
				float f = discrim(y, &d->pprev);
				for (int k = 0; k < 3; k++) poc_sample(&d->poc[k], f, d->freq, emit, user);
				if (d->flex) flex_sample(d->flex, f, d->freq, emit, user);
			}
			break;
		case SDR_AIS:
			for (int ch = 0; ch < 2; ch++) {
				aischan *a = &d->ais[ch];
				a->phase += a->step;
				if (a->phase > M_PI) a->phase -= 2 * M_PI;
				else if (a->phase < -M_PI) a->phase += 2 * M_PI;
				cf sh = x * (cosf((float)a->phase) + I * sinf((float)a->phase));
				if (cfir_push(&a->fir, sh, &y) && cfir_push(&a->ch, y, &y)) ais_sample(a, discrim(y, &a->prev), emit, user);
			}
			break;
		case SDR_APRS:
			if (cfir_push(&d->ap.fir, x, &y) && cfir_push(&d->ap.ch, y, &y)) aprs_sample(&d->ap, discrim(y, &d->ap.prev), d->freq, emit, user);
			break;
		case SDR_TETRA:
			if (d->tetra) tetra_sample(d->tetra, x, emit, user);
			break;
		case SDR_LRPT:
			if (d->lrpt) lrpt_sample(d->lrpt, x, emit, user);
			break;
		case SDR_DMR:
			if (d->dmr) dmr_sample(d->dmr, x, emit, user);
			break;
		case SDR_SONDE:
			if (d->rs41) rs41_sample(d->rs41, x, emit, user);
			break;
		case SDR_ISM:
			d->ism_emit = emit; d->ism_user = user;
			if (d->r433) ism433_sample(d->r433, x, emit, user);
			if (d->ism) ism_sample(d->ism, x, own_ism_emit, d);
			if (d->ism_pending && ++d->ism_pend_age >= DIG_FS) {   /* held 1 s */
				d->ism_pending = 0;
				if (!d->r433 || ism433_events(d->r433) == d->ism_pend_ev) emit(user, &d->ism_pend);
			}
			break;
		case SDR_ACARS:
			if (cfir_push(&d->ac.fir, x, &y) && cfir_push(&d->ac.ch, y, &y)) acars_sample(&d->ac, y, d->freq, emit, user);
			break;
		}
	}
}

void dig_process1(digital *d, float re, float im, dig_emit emit, void *user)
{
	float iq[2] = { re, im };
	dig_process(d, iq, 1, emit, user);
}

struct lrpt *dig_lrpt(digital *d) { return d ? d->lrpt : NULL; }
