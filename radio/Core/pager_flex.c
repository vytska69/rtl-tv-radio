/*
 * flex - FLEX pager decoder. GPL-2.0-or-later
 *
 * Written from the protocol description; field layouts cross-checked against multimon-ng
 * (whose code is GPL-3 and is not copied here) and tested with its independent FLEX generator.
 *
 * Frame (1.875 s):
 *   bit sync (1600 baud 2-FSK, alternating)  ->  SYNC1, 64 bits: mode code A (16) |
 *   0xA6C6AAAA | ~A  ->  16 dotting bits  ->  FIW (32 bits, LSB first)  ->  SYNC2 (25 ms
 *   at the data rate)  ->  data (1760 ms) = 11 blocks x 8 words, bit-interleaved; at 3200
 *   baud two streams (phases A/C) alternate symbol by symbol, 4-level adds phases B/D.
 * Words: BCH(31,21) + even parity, data in bits 0..20, first transmitted bit = bit 0.
 *   Bit-reversed, a FLEX word is exactly a POCSAG codeword, so the same check applies.
 */
#include "pager_flex.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#define FLEX_MARKER 0xA6C6AAAAu
#define PHASE_WORDS 88
#define MAV_N 16

enum { ST_SYNC1, ST_FIW, ST_SYNC2, ST_DATA };

struct flexdec {
	double fs;
	/* symbol recovery */
	float hist[MAV_N]; int hpos, hlen; float hsum;   /* moving average, ~half a symbol */
	float mid, env;                                  /* DC and outer deviation */
	double sps, acc;
	int lastsign;
	double pend;          /* timing correction seen at the last zero crossing */
	int have_pend, lastsym;
	/* framing */
	int state, polarity, baud, levels;
	uint64_t syncbuf;
	int count;
	uint32_t fiw;
	int cycle, frame;
	uint32_t phase[4][PHASE_WORDS];
	int bitcounter, toggle;
};

/* ------------------------------------------------------------------ BCH */

static uint32_t rev32(uint32_t x)
{
	x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
	x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
	x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
	x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);
	return (x >> 16) | (x << 16);
}

/* remainder of a POCSAG-layout codeword (data in bits 31..11), generator 0x769 */
static uint32_t bch_rem(uint32_t cw)
{
	uint32_t c = cw >> 1;
	for (int b = 30; b >= 10; b--)
		if (c & (1u << b)) c ^= (0x769u << (b - 10));
	return c & 0x3ff;
}

static int ok(uint32_t p) { return bch_rem(p) == 0 && !__builtin_parity(p); }

/* correct up to 2 bit errors (parity bit included in the check); returns 21 data bits or -1 */
static int32_t fix_word(uint32_t w)
{
	uint32_t p = rev32(w);
	if (ok(p)) return (int32_t)(w & 0x1FFFFF);
	for (int a = 0; a < 32; a++) {
		uint32_t t = p ^ (1u << a);
		if (ok(t)) return (int32_t)(rev32(t) & 0x1FFFFF);
	}
	for (int a = 0; a < 32; a++)
		for (int b = a + 1; b < 32; b++) {
			uint32_t t = p ^ (1u << a) ^ (1u << b);
			if (ok(t)) return (int32_t)(rev32(t) & 0x1FFFFF);
		}
	return -1;
}

/* ------------------------------------------------------------------ pages */

static const char BCD[17] = "0123456789 U -][";

static void emit_page(uint32_t capcode, const char *kind, const char *text, int baud, int levels,
                      uint32_t freq, dig_emit emit, void *user)
{
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = (double)time(NULL);
	it.kind = SDR_IT_PAGER;
	it.id = capcode;
	it.v1 = (double)freq;
	it.v2 = baud * (levels == 4 ? 2 : 1);   /* bit rate */
	snprintf(it.title, sizeof it.title, "%u FLEX", capcode);
	snprintf(it.text, sizeof it.text, "%s%s", kind, text);
	emit(user, &it);
}

static void decode_phase(flexdec *f, uint32_t *raw, uint32_t freq, dig_emit emit, void *user)
{
	int32_t w[PHASE_WORDS];
	for (int i = 0; i < PHASE_WORDS; i++) w[i] = fix_word(raw[i]);
#ifdef FLEX_DEBUG
	{ int bad = 0; for (int i = 0; i < PHASE_WORDS; i++) bad += w[i] < 0;
	  fprintf(stderr, "flex phase %c: %d bad words; first:", 'A' + (int)((raw - f->phase[0]) / PHASE_WORDS), bad);
	  for (int i = 0, k = 0; i < PHASE_WORDS && k < 8; i++) if (w[i] < 0) { fprintf(stderr, " %d", i); k++; }
	  fprintf(stderr, "\n"); }
#endif
	int32_t biw = w[0];
	if (biw < 0 || biw == 0 || biw == 0x1FFFFF) return;
	int voffset = (biw >> 10) & 0x3f;
	int aoffset = ((biw >> 8) & 0x03) + 1;
	if (voffset < aoffset || voffset + (voffset - aoffset) > PHASE_WORDS) return;

	for (int i = aoffset; i < voffset; i++) {
		int j = voffset + i - aoffset;              /* vector word of this address */
		int32_t aw = w[i], viw = w[j];
		if (aw < 0 || viw < 0 || aw == 0 || aw == 0x1FFFFF) continue;
		if (aw < 0x8001 || aw > 0x1E0000) continue;  /* long addresses: not handled */
		uint32_t capcode = (uint32_t)aw - 0x8000;
		int type = (viw >> 4) & 7;
		char text[200]; int n = 0;
		text[0] = 0;
		if (type == 5 || type == 0) {               /* alphanumeric (0 = secure, same layout) */
			int mw1 = (viw >> 7) & 0x7f;
			int len = (viw >> 14) & 0x7f;
			int mw2 = mw1 + len - 1;
			if (len < 1 || mw1 >= PHASE_WORDS || mw2 >= PHASE_WORDS) continue;
			int32_t hdr = w[mw1];
			if (hdr < 0) continue;
			int frag = (hdr >> 11) & 3;
			int bad = 0;
			for (int k = mw1 + 1; k <= mw2 && n < (int)sizeof text - 4; k++) {
				int32_t dw = w[k];
				if (dw < 0) { bad = 1; break; }
				for (int c = 0; c < 3; c++) {
					if (c == 0 && k == mw1 + 1 && frag == 3) continue;   /* signature */
					int ch = (dw >> (7 * c)) & 0x7f;
					if (ch == 0x03 || ch == 0) continue;
					if (ch >= 32 && ch < 127) text[n++] = (char)ch;
					else if (ch == '\n' || ch == '\r') text[n++] = ' ';
				}
			}
			if (bad || n == 0) continue;
			text[n] = 0;
			emit_page(capcode, "", text, f->baud, f->levels, freq, emit, user);
		} else if (type == 3 || type == 4 || type == 7) {   /* numeric */
			int w1 = (viw >> 7) & 0x7f;
			int w2 = ((viw >> 14) & 0x07) + w1;
			if (w1 + 1 >= PHASE_WORDS || w2 + 1 >= PHASE_WORDS) continue;
			int32_t dw = w[w1];
			w1++; w2++;
			int count = type == 7 ? 14 : 6, digit = 0, bad = dw < 0;
			for (int k = w1; k <= w2 && !bad; k++) {
				for (int b = 0; b < 21; b++) {
					digit = (digit >> 1) & 0x0F;
					if (dw & 1) digit ^= 0x08;
					dw >>= 1;
					if (--count == 0) {
						if (digit != 0x0C && n < (int)sizeof text - 2) text[n++] = BCD[digit];
						count = 4;
					}
				}
				if (k < w2) { dw = w[k]; if (dw < 0) bad = 1; }
			}
			if (bad) continue;
			while (n > 0 && text[n - 1] == ' ') n--;
			text[n] = 0;
			emit_page(capcode, "", text, f->baud, f->levels, freq, emit, user);
		} else if (type == 2) {
			emit_page(capcode, "(tone)", "", f->baud, f->levels, freq, emit, user);
		}
		/* 1 = short instruction (group set-up), 6 = binary: not shown */
	}
}

static void decode_frame(flexdec *f, uint32_t freq, dig_emit emit, void *user)
{
	decode_phase(f, f->phase[0], freq, emit, user);                     /* A */
	if (f->levels == 4) decode_phase(f, f->phase[1], freq, emit, user); /* B */
	if (f->baud == 3200) {
		decode_phase(f, f->phase[2], freq, emit, user);                 /* C */
		if (f->levels == 4) decode_phase(f, f->phase[3], freq, emit, user); /* D */
	}
}

/* ------------------------------------------------------------------ framing */

static int sync_mode(flexdec *f, uint64_t buf)
{
	uint32_t marker = (uint32_t)(buf >> 16);
	uint16_t hi = (uint16_t)(buf >> 48), lo = (uint16_t)~(uint16_t)buf;
	if (__builtin_popcount(marker ^ FLEX_MARKER) > 3 || __builtin_popcount((uint32_t)(hi ^ lo)) > 3) return 0;
	static const struct { uint16_t code; int baud, levels; } modes[] = {
		{ 0x870C, 1600, 2 }, { 0xB068, 1600, 4 }, { 0x7B18, 3200, 2 }, { 0xDEA0, 3200, 4 }, { 0x4C7C, 3200, 4 },
	};
	for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++)
		if (__builtin_popcount((uint32_t)(modes[i].code ^ hi)) < 4) {
			f->baud = modes[i].baud; f->levels = modes[i].levels;
			return 1;
		}
	return 0;
}

static void set_rate(flexdec *f, int baud)
{
	f->sps = f->fs / baud;
	f->hlen = (int)(f->sps * 0.5 + 0.5);
	if (f->hlen < 1) f->hlen = 1;
	if (f->hlen > MAV_N) f->hlen = MAV_N;
	f->hsum = 0; f->hpos = 0;
	memset(f->hist, 0, sizeof f->hist);
}

static void enter_sync1(flexdec *f)
{
	f->state = ST_SYNC1;
	set_rate(f, 1600);
}

static void symbol(flexdec *f, int sym, uint32_t freq, dig_emit emit, void *user)
{
	int rs = f->polarity ? 3 - sym : sym;          /* rectified symbol */
	switch (f->state) {
	case ST_SYNC1: {
		f->syncbuf = (f->syncbuf << 1) | (uint64_t)(sym < 2);
		if (sync_mode(f, f->syncbuf)) f->polarity = 0;
		else if (sync_mode(f, ~f->syncbuf)) f->polarity = 1;
		else break;
		f->state = ST_FIW; f->count = 0; f->fiw = 0;
		break;
	}
	case ST_FIW:
		if (++f->count > 16) f->fiw = (f->fiw >> 1) | (rs > 1 ? 0x80000000u : 0);
		if (f->count == 48) {
			int32_t d = fix_word(f->fiw);
			int sum = 0;
			if (d >= 0) for (int k = 0; k < 5; k++) sum += (d >> (4 * k)) & 0xF;
			if (d < 0 || ((sum + ((d >> 20) & 1)) & 0xF) != 0xF) { enter_sync1(f); break; }
			f->cycle = (d >> 4) & 0xF; f->frame = (d >> 8) & 0x7F;
			f->state = ST_SYNC2; f->count = 0;
			set_rate(f, f->baud);
		}
		break;
	case ST_SYNC2:
		if (++f->count == f->baud * 25 / 1000) {
			f->state = ST_DATA; f->count = 0; f->bitcounter = 0; f->toggle = 0;
			memset(f->phase, 0, sizeof f->phase);
		}
		break;
	case ST_DATA: {
		int a = rs > 1, b = f->levels == 4 ? (rs == 1 || rs == 2) : 0;
		if (f->baud == 1600) f->toggle = 0;
		unsigned idx = ((f->bitcounter >> 5) & 0xFFF8) | (f->bitcounter & 7);
		if (idx < PHASE_WORDS) {
			int p0 = f->toggle ? 2 : 0;
			f->phase[p0][idx] = (f->phase[p0][idx] >> 1) | (a ? 0x80000000u : 0);
			f->phase[p0 + 1][idx] = (f->phase[p0 + 1][idx] >> 1) | (b ? 0x80000000u : 0);
		}
		if (f->baud == 3200) f->toggle ^= 1;
		if (f->baud == 1600 || f->toggle == 0) f->bitcounter++;
		if (++f->count == f->baud * 1760 / 1000) {
			decode_frame(f, freq, emit, user);
			enter_sync1(f);
		}
		break;
	}
	}
}

/* ------------------------------------------------------------------ API */

flexdec *flex_new(double fs)
{
	flexdec *f = calloc(1, sizeof *f);
	if (!f) return NULL;
	f->fs = fs;
	f->env = 0.5f;
	enter_sync1(f);
	f->acc = f->sps * 0.5;
	return f;
}

void flex_free(flexdec *f) { free(f); }

void flex_sample(flexdec *f, float v, uint32_t freq, dig_emit emit, void *user)
{
	/* data filter: moving average over ~half a symbol */
	f->hsum += v - f->hist[f->hpos];
	f->hist[f->hpos] = v;
	if (++f->hpos >= f->hlen) f->hpos = 0;
	float x = f->hsum / (float)f->hlen;
	/* DC tracks slowly (frequency offset); the outer level is learnt on the 2-level sync */
	/* hold the zero level during data: 4-level data is not balanced and would drag it */
	if (f->state != ST_DATA) f->mid += (x - f->mid) * 0.0004f;
	float c = x - f->mid;

	int sign = c > 0;
	f->acc -= 1.0;
	int four = f->state == ST_DATA && f->levels == 4;
	if (f->acc <= 0.0) {
		int sym;
		/* outer deviation, measured mid-symbol on the 2-level parts (sync, FIW, 2-level data) */
		if (!four) f->env += (fabsf(c) - f->env) * 0.05f;
		float t = f->env * (2.0f / 3.0f);
		if (!four) sym = c > 0 ? 3 : 0;
		else if (c > t) sym = 3; else if (c > 0) sym = 2; else if (c > -t) sym = 1; else sym = 0;
		/* 4-level: only a swing between the two outer levels crosses zero half-way between
		   symbols; crossings next to an inner level come early or late and would pull the clock */
		if (four && f->have_pend && ((f->lastsym == 0 && sym == 3) || (f->lastsym == 3 && sym == 0)))
			f->acc += f->pend;
		f->have_pend = 0;
		f->lastsym = sym;
		symbol(f, sym, freq, emit, user);
		f->acc += f->sps;
	}
	if (sign != f->lastsign) {
		double corr = (f->sps * 0.5 - f->acc) * 0.25;   /* DPLL */
		if (four) { f->pend = corr; f->have_pend = 1; }
		else f->acc += corr;
	}
	f->lastsign = sign;
}
