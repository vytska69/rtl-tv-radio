/*
 * tetra - TETRA downlink cell information. GPL-3.0-or-later
 * Written from ETSI EN 300 392-2 V3.8.1: clauses 5.5 (pi/4-DQPSK), 8.2.3-8.2.5 and 8.3.1
 * (coding), 9.4.4 (bursts), 18.4.2 / 21.4.4 (SYNC, SYSINFO).
 */
#include "tetra.h"
#include "tetravoice.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>

#define SYM_RATE 18000.0
#define RRC_SPAN 8                     /* symbols */
#define RRC_MAX 160
#define YRING 64
#define BRING 4096                      /* bit ring, > 2 bursts */

static const uint8_t SYNC_Y[38] = { 1,1,0,0,0,0,0,1,1,0,0,1,1,1,0,0,1,1,1,0,1,0,0,1,1,1,0,0,0,0,0,1,1,0,0,1,1,1 };
/* 9.4.4.3.2 normal training sequences (NDB): n1 (one logical channel, TCH or SCH/F), p2 (two half blocks) */
static const uint8_t NORM_N[22] = { 1,1,0,1,0,0,0,0,1,1,1,0,1,0,0,1,1,1,0,1,0,0 };
static const uint8_t NORM_P[22] = { 0,1,1,1,1,0,1,0,0,1,0,0,0,0,1,1,0,1,1,1,1,0 };

struct tetra {
	uint32_t freq;
	double fs, sps;
	/* carrier correction */
	double nco, dnco;
	/* matched filter */
	float rrc[RRC_MAX];
	int nrrc;
	float complex xin[2 * RRC_MAX];
	int xp;
	/* timing (Gardner) */
	float complex y[YRING];
	long n;                 /* index of the newest filtered sample */
	double tnext;
	float complex prev_sym;
	float pwr;
	float pfast, ppeak, pfloor; int on, gate;
	struct tetra *dmo;      /* second receiver with the burst gate, for direct mode only */   /* burst gate: a direct-mode radio sends one slot in four, noise between */
	/* AFC */
	float complex afc;
	int afc_n;
	/* bits */
	float soft[BRING];
	uint8_t hard[BRING];
	long nb;
	long pending[8];
	int npend;
	long ndbpend[8];        /* normal-burst starts awaiting block 2 (bit 1, 0-based) */
	int nndb;
	/* results */
	unsigned syncs, bsch_ok, bnch_ok, schf_ok, tchs_ok, calls, dmo_ok;
	int last_enc;           /* encryption mode last seen on a traffic grant, -1 none yet */
	int cell_enc;           /* the cell offers encryption, -1 not known yet */
	int have_sync;
	unsigned mcc, mnc, cc;
	int ecc_order;          /* which bit order of the extended colour code worked, -1 unknown */
	unsigned cell_band, cell_off;  /* serving cell band + offset, for computing assigned carrier freq */
	double cell_fdl;               /* serving cell main carrier (Hz), 0 until SYSINFO is decoded */
	long last_ok;           /* symbol count at the last good BSCH */
	long nsym;
	int hunt;               /* coarse offset step tried while no burst decodes */
	char last[4][192];
	double last_t[4];
	tetra_emit emit;
	tetra_voice_cb voice;
	void *voice_user;
	void *user;
};

/* ------------------------------------------------------------ coding (clause 8.2) */

/* 8.2.5.2: p(k) = sum c_i p(k-i), c_i = 1 for i = 1,2,4,5,7,8,10,11,12,16,22,23,26,32;
   p(k) = e(1-k) for k = -29..0, p(-31) = p(-30) = 1 */
void tetra_scramble_seq(uint32_t ecc30, uint8_t *p, int n)
{
	static const int taps[] = { 1, 2, 4, 5, 7, 8, 10, 11, 12, 16, 22, 23, 26, 32 };
	uint8_t r[32 + 432];
	/* r[j] = p(j - 31), j = 0..31 holds p(-31)..p(0) */
	r[0] = r[1] = 1;
	for (int k = -29; k <= 0; k++) {
		int e = 1 - k;                                  /* e(1..30) */
		r[k + 31] = (ecc30 >> (30 - e)) & 1;
	}
	for (int k = 1; k <= n; k++) {
		int v = 0;
		for (unsigned t = 0; t < sizeof taps / sizeof *taps; t++) v ^= r[k - taps[t] + 31];
		r[k + 31] = (uint8_t)v;
		p[k - 1] = (uint8_t)v;
	}
}

/* 8.2.3.3: CRC-CCITT polynomial, register preset to ones, parity inverted */
uint16_t tetra_crc16(const uint8_t *bits, int n)
{
	uint16_t c = 0xFFFF;
	for (int i = 0; i < n; i++) {
		int fb = ((c >> 15) & 1) ^ (bits[i] & 1);
		c = (uint16_t)(c << 1);
		if (fb) c ^= 0x1021;
	}
	return (uint16_t)~c;
}

/* mother code outputs for state (b(k-1)..b(k-4) in bits 0..3) and input b */
static const uint8_t G[4] = { 0x13, 0x1D, 0x17, 0x1B };  /* bit j = coefficient of D^j */
static int conv_out(int state, int b, int i)
{
	int reg = b | (state << 1);                          /* bit j = b(k-j) */
	return __builtin_parity(reg & G[i]);
}

/* 8.2.3.1.3: rate 2/3, t = 3, P = 1,2,5: b3(j) = V(8((j-1) div 3) + P(j - 3((j-1) div 3))) */
static int punct_index(int j)                            /* 1-based j -> 1-based V index */
{
	static const int P[3] = { 1, 2, 5 };
	int q = (j - 1) / 3;
	return 8 * q + P[j - 1 - 3 * q];
}

/* soft Viterbi: soft[k] > 0 means 1; returns K2 decoded type-2 bits (tail forced to 0) */
static void viterbi(const float *soft3, int K3, int K2, uint8_t *out)
{
	float *V = calloc((size_t)(4 * K2 + 8), sizeof *V);
	for (int j = 1; j <= K3; j++) { int k = punct_index(j); if (k <= 4 * K2) V[k - 1] = soft3[j - 1]; }
	float m[16], nm[16];
	uint8_t (*dec)[16] = malloc((size_t)K2 * 16);
	for (int s = 0; s < 16; s++) m[s] = s ? -1e9f : 0;
	for (int k = 0; k < K2; k++) {
		for (int s = 0; s < 16; s++) nm[s] = -1e30f;
		for (int s = 0; s < 16; s++) {
			if (m[s] < -1e8f) continue;
			for (int b = 0; b < 2; b++) {
				float met = m[s];
				for (int i = 0; i < 4; i++) {
					float v = V[4 * k + i];
					met += conv_out(s, b, i) ? v : -v;
				}
				int ns = ((s << 1) | b) & 15;
				if (met > nm[ns]) { nm[ns] = met; dec[k][ns] = (uint8_t)s; }
			}
		}
		memcpy(m, nm, sizeof m);
	}
	int s = 0;                                           /* tail bits return the coder to state 0 */
	for (int k = K2 - 1; k >= 0; k--) { out[k] = s & 1; s = dec[k][s]; }
	free(dec);
	free(V);
}

/* descramble, deinterleave (8.2.4.1: b4(k) = b3(i), k = 1 + (a*i mod K)), decode, check CRC */
static int decode_block(const float *soft5, int K, int a, uint32_t ecc, int K1, uint8_t *type1)
{
	uint8_t p[432];
	float b4[432], b3[432];
	tetra_scramble_seq(ecc, p, K);
	for (int k = 0; k < K; k++) b4[k] = p[k] ? -soft5[k] : soft5[k];
	for (int i = 1; i <= K; i++) b3[i - 1] = b4[(a * i) % K];
	int K2 = K1 + 16 + 4;
	uint8_t b2[300];
	viterbi(b3, K, K2, b2);
	uint16_t crc = tetra_crc16(b2, K1), got = 0;
	for (int i = 0; i < 16; i++) got = (uint16_t)((got << 1) | b2[K1 + i]);
	if (crc != got) return 0;
	memcpy(type1, b2, (size_t)K1);
	return 1;
}

static uint32_t bits(const uint8_t *b, int *pos, int n)
{
	uint32_t v = 0;
	for (int i = 0; i < n; i++) v = (v << 1) | b[(*pos)++];
	return v;
}

static uint32_t ecc_make(unsigned mcc, unsigned mnc, unsigned cc, int order)
{
	uint32_t a = ((uint32_t)mcc << 20) | ((uint32_t)mnc << 6) | cc;          /* MCC | MNC | CC, MSB first */
	uint32_t b = ((uint32_t)cc << 24) | ((uint32_t)mnc << 10) | mcc;         /* CC | MNC | MCC */
	uint32_t v = (order & 2) ? b : a;
	if (order & 1) {                                                          /* reversed bit order */
		uint32_t r = 0;
		for (int i = 0; i < 30; i++) r |= ((v >> i) & 1) << (29 - i);
		v = r;
	}
	return v;
}

/* ------------------------------------------------------------ output */

static void say(tetra *t, uint32_t id, const char *title, const char *text)
{
	double now = (double)time(NULL);
	int old = 0;
	for (int i = 0; i < 4; i++) {
		if (!strcmp(text, t->last[i])) { if (now - t->last_t[i] < 60) return; old = i; break; }
		if (t->last_t[i] < t->last_t[old]) old = i;
	}
	snprintf(t->last[old], sizeof t->last[old], "%s", text);   /* same text again within a minute is dropped */
	t->last_t[old] = now;
	sdr_item it; memset(&it, 0, sizeof it);
	it.t = now;
	it.kind = SDR_IT_LOG;
	it.id = id;
	it.v3 = (double)t->freq;
	snprintf(it.title, sizeof it.title, "%s", title);
	snprintf(it.text, sizeof it.text, "%s", text);
	if (t->emit) t->emit(t->user, &it);
}

static void parse_sysinfo(tetra *t, const uint8_t *b)
{
	int p = 0;
	if (bits(b, &p, 2) != 2 || bits(b, &p, 2) != 0) return;      /* broadcast PDU, SYSINFO */
	unsigned carrier = bits(b, &p, 12), band = bits(b, &p, 4), off = bits(b, &p, 2);
	unsigned duplex = bits(b, &p, 3), rev = bits(b, &p, 1), nsec = bits(b, &p, 2);
	unsigned txp = bits(b, &p, 3), rxmin = bits(b, &p, 4);
	bits(b, &p, 4); bits(b, &p, 4);                              /* access parameter, downlink timeout */
	bits(b, &p, 1); bits(b, &p, 16);  /* flag: which of hyperframe number / CCK id follows (alternates) */
	bits(b, &p, 2); bits(b, &p, 20);                             /* optional field */
	unsigned la = bits(b, &p, 14);
	bits(b, &p, 16);                                             /* subscriber class */
	unsigned svc = bits(b, &p, 12);
	static const double offs[4] = { 0, 6.25, -6.25, 12.5 };
	double fdl = band * 100e6 + carrier * 25e3 + offs[off] * 1e3;
	t->cell_band = band; t->cell_off = off; t->cell_fdl = fdl;
	t->cell_enc = (svc >> 1) & 1;
	int enc = (svc >> 1) & 1, voice = (svc >> 5) & 1, data = (svc >> 4) & 1, sndcp = (svc >> 2) & 1;
	int reg = (svc >> 11) & 1;
	char text[192], sv[64] = "";
	int o = 0;
	if (voice) o += snprintf(sv + o, sizeof sv - o, "%svoice", o ? ", " : "");
	if (data) o += snprintf(sv + o, sizeof sv - o, "%sdata", o ? ", " : "");
	if (sndcp) o += snprintf(sv + o, sizeof sv - o, "%spacket data", o ? ", " : "");
	snprintf(text, sizeof text, "TETRA cell MCC %u MNC %u LA %u, carrier %.4f MHz, encryption %s, services: %s; registration %s",
	         t->mcc, t->mnc, la, fdl / 1e6, enc ? "available" : "not offered", o ? sv : "none",
	         reg ? "required" : "not required");
	(void)txp; (void)rxmin; (void)nsec; (void)rev;
	(void)duplex;
	char title[32];
	snprintf(title, sizeof title, "TETRA %u-%u LA %u", t->mcc, t->mnc, la);
	say(t, (t->mcc << 14) ^ t->mnc ^ (la << 24), title, text);
}

/* Parse a downlink MAC-RESOURCE PDU header (21.4.3.1, pi/4-DQPSK) just far enough to read the
 * encryption mode and whether it grants a traffic channel. s = SCH/F type-1 bits (268). */
static void parse_mac_resource(tetra *t, const uint8_t *s, int ns)
{
	int p = 0;
	if (bits(s, &p, 2) != 0) return;                 /* 00 = MAC-RESOURCE on the downlink */
	bits(s, &p, 1);                                  /* fill bit indication */
	bits(s, &p, 1);                                  /* position of grant */
	unsigned enc = bits(s, &p, 2);                   /* 00 not encrypted, else see EN 300 392-7 */
	bits(s, &p, 1);                                  /* random access flag */
	unsigned li = bits(s, &p, 6);                    /* length indication */
	unsigned at = bits(s, &p, 3);                    /* address type */
	if (at == 0) return;                             /* null PDU */
	(void)li;
	unsigned ssi = 0;
	if (at == 1 || at == 3 || at == 4) ssi = bits(s, &p, 24);            /* SSI/USSI/SMI */
	else if (at == 2) bits(s, &p, 10);                                   /* event label */
	else if (at == 5 || at == 7) { ssi = bits(s, &p, 24); bits(s, &p, 10); }   /* +event label */
	else if (at == 6) { ssi = bits(s, &p, 24); bits(s, &p, 6); }        /* SSI + usage marker */
	if (bits(s, &p, 1)) bits(s, &p, 4);              /* power control flag + element */
	int slot_grant = bits(s, &p, 1);                 /* slot granting flag */
	if (slot_grant) bits(s, &p, 8);                  /* basic slot granting element */
	int chan_alloc = bits(s, &p, 1);                 /* channel allocation flag */
	double tfreq = 0;
	if (chan_alloc) {
		bits(s, &p, 2);                              /* allocation type */
		bits(s, &p, 4);                              /* timeslot assigned */
		bits(s, &p, 2);                              /* up/downlink assigned */
		bits(s, &p, 1);                              /* CLCH permission */
		bits(s, &p, 1);                              /* cell change flag */
		unsigned tcar = bits(s, &p, 12);             /* carrier number of the assigned channel */
		int extf = bits(s, &p, 1);                   /* extended carrier numbering */
		unsigned tband = t->cell_band, toff = t->cell_off;
		if (extf) { tband = bits(s, &p, 4); toff = bits(s, &p, 2); bits(s, &p, 3); bits(s, &p, 1); }   /* band, offset, duplex spacing, reverse */
		static const double offs[4] = { 0, 6.25, -6.25, 12.5 };
		tfreq = tband * 100e6 + tcar * 25e3 + offs[toff & 3] * 1e3;
	}
	if (p > ns) return;                              /* ran past the block: not a real header */
	/* plausibility: a network assigns traffic carriers near its own main carrier. A carrier far away
	 * (e.g. 968 or 307 MHz on a 390 MHz net) means the header was mis-read, so its encryption bits
	 * cannot be trusted either. */
	if (chan_alloc && t->cell_fdl > 0 && fabs(tfreq - t->cell_fdl) > 10e6) return;

	/* a traffic channel is being assigned when there is a slot grant or a channel allocation */
	if (slot_grant || chan_alloc) {
		t->calls++;
		t->last_enc = (int)enc;
		char text[192], title[40], freqs[48] = "";
		if (tfreq > 0) snprintf(freqs, sizeof freqs, " on carrier %.4f MHz", tfreq / 1e6);
		snprintf(title, sizeof title, "TETRA %u-%u call", t->mcc, t->mnc);
		if (ssi == 0xFFFFFFu)   /* all-stations address: a network broadcast, not a call to a user/group */
			snprintf(text, sizeof text, "TETRA network broadcast on cell MCC %u MNC %u (all-stations address)%s%s",
			         t->mcc, t->mnc, chan_alloc ? ", channel assigned" : "", freqs);
		else
			snprintf(text, sizeof text, "TETRA call on cell MCC %u MNC %u%s%u: %s%s%s",
			         t->mcc, t->mnc, ssi ? " to SSI " : "", ssi,
			         enc ? "voice/data encrypted (air-interface encryption on)" : "clear, not encrypted",
			         chan_alloc ? ", channel assigned" : "", freqs);
		say(t, 0x7e000000u ^ ssi ^ (enc << 4), title, text);
	}
}

static void decode_ndb(tetra *t, long start, int is_p)  /* start = burst bit 1 (0-based) */
{
	if (!t->have_sync || t->ecc_order < 0) return;
	uint32_t ecc = ecc_make(t->mcc, t->mnc, t->cc, t->ecc_order);
	if (!is_p) {
		/* training seq 1: one logical channel over both blocks -> SCH/F (432 type-4, 268 type-1) */
		float b[432]; uint8_t s[268];
		for (int i = 0; i < 216; i++) b[i] = t->soft[(start + 14 + i) % BRING];        /* bkn1: bits 15-230 */
		for (int i = 0; i < 216; i++) b[216 + i] = t->soft[(start + 282 + i) % BRING]; /* bkn2: bits 283-498 */
		if (decode_block(b, 432, 103, ecc, 268, s)) { t->schf_ok++; parse_mac_resource(t, s, 268); return; }
		/* not SCH/F: try full-slot speech (TCH/S). Descramble type-5 -> type-4, then channel-decode. */
		{
			uint8_t p5[432]; float t4[432];
			tetra_scramble_seq(ecc, p5, 432);
			for (int i = 0; i < 432; i++) t4[i] = p5[i] ? -b[i] : b[i];
			uint8_t fa[137], fb[137];
			if (tetra_tchs_decode(t4, fa, fb)) {
				t->tchs_ok++;
				/* Air-interface encryption is applied before the channel coding, so encrypted speech frames
				   pass the CRC too, and the codec turns them into voice-like babble.  Play only when the network
				   has shown the traffic is clear: a clear grant, or a cell that offers no encryption at all. */
				int clear = t->last_enc == 0 || (t->last_enc < 0 && t->cell_enc == 0);
				if (clear && t->voice) t->voice(t->voice_user, fa, fb);
				else if (!clear) {
					char text[160], title[40];
					snprintf(title, sizeof title, "TETRA %u-%u", t->mcc, t->mnc);
					snprintf(text, sizeof text, "Speech frames heard on this carrier, but %s: not played (encrypted speech would only be babble).",
					         t->last_enc > 0 ? "the calls are encrypted" : "it is not yet known whether they are encrypted");
					say(t, 0x7d000000u ^ (uint32_t)t->last_enc, title, text);
				}
			}
		}
	} else {
		/* training seq 2: two independent half blocks (SCH/HD, 216 type-4, 124 type-1) */
		float b[216]; uint8_t s[124];
		for (int half = 0; half < 2; half++) {
			long o = half ? start + 282 : start + 14;
			for (int i = 0; i < 216; i++) b[i] = t->soft[(o + i) % BRING];
			if (decode_block(b, 216, 101, ecc, 124, s)) t->schf_ok++;   /* SCH/HD MAC (addressing only) */
		}
	}
}

/* ---- TETRA Direct Mode (EN 300 396-2/-3): radios talking to each other without the network.  Its
   synchronization burst (DSB) has the same SCH/S block and training as a TMO sync burst (so it is found
   by the same hunt), then the SCH/H block right after the training (burst bit 253, not 283).  Both are
   scrambled with the all-zero code.  The layout and fields follow the standard; checked against OnAir's
   generator, not yet on a real DMO signal. */
static void decode_dmo(tetra *t, tetra *log, const uint8_t *s, long start)
{
	int p = 0;
	bits(s, &p, 4);
	unsigned ptype = bits(s, &p, 2), comm = bits(s, &p, 2);
	bits(s, &p, 1); bits(s, &p, 1);
	bits(s, &p, 2);
	unsigned slot = bits(s, &p, 2) + 1, frame = bits(s, &p, 5), aie = bits(s, &p, 2);
	if (ptype != 0 || frame < 1 || frame > 18) return;
	float hb[216];
	for (int i = 0; i < 216; i++) hb[i] = t->soft[(start + 252 + i) % BRING];
	uint8_t h[124];
	if (!decode_block(hb, 216, 101, 0, 124, h)) return;
	log->dmo_ok++;
	int q = 0;
	unsigned rep = bits(h, &q, 10);
	bits(h, &q, 1);
	if (bits(h, &q, 1)) bits(h, &q, 4);
	bits(h, &q, 2);
	unsigned dt = bits(h, &q, 2), dst = dt != 2 ? bits(h, &q, 24) : 0;
	unsigned st = bits(h, &q, 2), src = st != 2 ? bits(h, &q, 24) : 0;
	unsigned mni = bits(h, &q, 24), mt = bits(h, &q, 5);
	int known = 0, e2e = 0, grp = 0;
	if (mt == 8 || mt == 9) {   /* DM-SETUP / DM-SETUP PRES: call details */
		bits(h, &q, 1); bits(h, &q, 1); bits(h, &q, 1); bits(h, &q, 3);
		bits(h, &q, 1); bits(h, &q, 2); bits(h, &q, 1); bits(h, &q, 1);
		bits(h, &q, 4); bits(h, &q, 4); bits(h, &q, 2);
		e2e = (int)bits(h, &q, 1); grp = (int)bits(h, &q, 1); known = 1;
	}
	static const char *cm[4] = { "radio to radio", "through a DMO repeater", "through a gateway to the network", "through a repeater and gateway" };
	const char *what;
	switch (mt) {
	case 8: case 9: what = grp ? "group call set-up" : "individual call set-up"; break;
	case 10: case 12: what = "call connected"; break;
	case 11: case 14: what = "call released"; break;
	case 13: what = "channel occupied by a call"; break;
	case 15: what = "end of transmission"; break;
	case 16: case 17: what = "request to talk"; break;
	case 21: what = "information"; break;
	case 1: case 22: case 23: case 24: what = "short data message"; break;
	case 2: case 3: what = "timing exchange"; break;
	default: what = "signalling"; break;
	}
	char text[192], title[32], adr[64] = "";
	if (st != 2 && dt != 2) snprintf(adr, sizeof adr, ", from radio %u to %s %u", src, grp ? "group" : "radio", dst);
	else if (st != 2) snprintf(adr, sizeof adr, ", from radio %u", src);
	const char *enc = aie ? "air interface encrypted" : known && e2e ? "end-to-end encrypted" : known ? "not encrypted" : "air interface not encrypted";
	snprintf(text, sizeof text, "TETRA direct mode (DMO), %s: %s%s. Network MCC %u MNC %u, slot %u, %s%s.",
	         cm[comm], what, adr, mni >> 14, mni & 0x3FFF, slot, enc, rep && comm & 1 ? ", repeater present" : "");
	snprintf(title, sizeof title, "TETRA DMO %u-%u", mni >> 14, mni & 0x3FFF);
	say(log, src ? src : mni, title, text);
}

static void decode_burst(tetra *t, long start)       /* start = bit index of burst bit 1 */
{
	float sb[120], b2[216];
	for (int i = 0; i < 120; i++) sb[i] = t->soft[(start + 94 + i) % BRING];
	for (int i = 0; i < 216; i++) b2[i] = t->soft[(start + 282 + i) % BRING];
	uint8_t s[60];
	if (!decode_block(sb, 120, 11, 0, 60, s)) return;
	t->bsch_ok++;
	t->last_ok = t->nsym;
	int p = 0;
	unsigned sys = bits(s, &p, 4), cc = bits(s, &p, 6), tn = bits(s, &p, 2), fn = bits(s, &p, 5), mn = bits(s, &p, 6);
	unsigned share = bits(s, &p, 2);
	bits(s, &p, 3); bits(s, &p, 1); bits(s, &p, 1); bits(s, &p, 1);
	unsigned mcc = bits(s, &p, 10), mnc = bits(s, &p, 14);
	unsigned nbr = bits(s, &p, 2), load = bits(s, &p, 2);
	/* both receivers may read a direct-mode burst (the gated one between bursts, the main one when the channel
	   is busy all the time); they share one message list so a burst is told once */
	if ((sys & 0x8) != 0) { decode_dmo(t, t->gate || !t->dmo ? t : t->dmo, s, start); return; }
	if (t->gate) return;                              /* the direct-mode receiver leaves cells to the main one */   /* direct mode (DMO): radio to radio, not a cell */
	t->have_sync = 1;
	t->mcc = mcc; t->mnc = mnc; t->cc = cc;
	static const char *sh[4] = { "continuous", "carrier sharing", "MCCH sharing", "traffic carrier sharing" };
	static const char *ld[4] = { "unknown", "low", "medium", "high" };
	char text[192], title[32];
	snprintf(text, sizeof text, "TETRA base station: MCC %u MNC %u, colour code %u, %s, cell load %s, neighbour info %s",
	         mcc, mnc, cc, sh[share], ld[load], nbr ? "broadcast" : "not broadcast");
	(void)tn; (void)fn; (void)mn;
	snprintf(title, sizeof title, "TETRA %u-%u", mcc, mnc);
	say(t, (mcc << 14) ^ mnc, title, text);

	/* block 2: BNCH or SCH/HD, scrambled with the extended colour code */
	uint8_t b[124];
	int o0 = t->ecc_order >= 0 ? t->ecc_order : 0, o1 = t->ecc_order >= 0 ? t->ecc_order : 3;
	for (int o = o0; o <= o1; o++) {
		if (decode_block(b2, 216, 101, ecc_make(mcc, mnc, cc, o), 124, b)) {
			t->ecc_order = o;
			t->bnch_ok++;
			parse_sysinfo(t, b);
			break;
		}
	}
}

/* ------------------------------------------------------------ demodulator */

static tetra *tetra_make(uint32_t freq, double fs)
{
	tetra *t = calloc(1, sizeof *t);
	if (!t) return NULL;
	t->freq = freq;
	t->fs = fs;
	t->sps = fs / SYM_RATE;
	int n = (int)(RRC_SPAN * t->sps) | 1;
	if (n > RRC_MAX) n = RRC_MAX | 1;
	t->nrrc = n;
	double a = 0.35, sum = 0;
	for (int i = 0; i < n; i++) {
		double x = (i - (n - 1) / 2.0) / t->sps, h;
		if (fabs(x) < 1e-9) h = 1 - a + 4 * a / M_PI;
		else if (fabs(fabs(4 * a * x) - 1) < 1e-6) h = a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
		else h = (sin(M_PI * x * (1 - a)) + 4 * a * x * cos(M_PI * x * (1 + a))) / (M_PI * x * (1 - (4 * a * x) * (4 * a * x)));
		t->rrc[i] = (float)h; sum += h;
	}
	for (int i = 0; i < n; i++) t->rrc[i] /= (float)sum;
	t->tnext = t->sps;
	t->pwr = 1e-6f;
	t->pfloor = 1e30f;   /* drops to the noise at once */
	t->ecc_order = -1;
	t->last_enc = -1;
	t->cell_enc = -1;
	for (int i = 0; i < 4; i++) t->last_t[i] = -1e9;
	return t;
}

tetra *tetra_new(uint32_t freq, double fs)
{
	tetra *t = tetra_make(freq, fs);
	if (t && (t->dmo = tetra_make(freq, fs)) != NULL) t->dmo->gate = 1;
	return t;
}

void tetra_free(tetra *t) { if (t) free(t->dmo); free(t); }

void tetra_stats(const tetra *t, unsigned *syncs, unsigned *bsch_ok, unsigned *bnch_ok)
{
	if (syncs) *syncs = t->syncs;
	if (bsch_ok) *bsch_ok = t->bsch_ok;
	if (bnch_ok) *bnch_ok = t->bnch_ok;
}

double tetra_offset_hz(const tetra *t) { return -t->dnco * t->fs / (2 * M_PI); }
unsigned tetra_schf_ok(const tetra *t) { return t->schf_ok; }
unsigned tetra_calls(const tetra *t) { return t->calls; }
unsigned tetra_tchs_ok(const tetra *t) { return t->tchs_ok; }
void tetra_set_voice_cb(tetra *t, tetra_voice_cb cb, void *user) { if (t) { t->voice = cb; t->voice_user = user; } }
int tetra_last_enc(const tetra *t) { return t->last_enc; }

static float complex yat(const tetra *t, double pos)     /* linear interpolation of filtered samples */
{
	long i = (long)floor(pos);
	float f = (float)(pos - i);
	float complex a = t->y[i & (YRING - 1)], b = t->y[(i + 1) & (YRING - 1)];
	return a + (b - a) * f;
}

static void symbol(tetra *t, float complex s)
{
	/* no burst for 1.5 s: the 4th-power AFC is ambiguous by 4.5 kHz, try the next coarse step */
	if (t->gate && !t->on) t->last_ok++;                 /* direct mode: only time with a signal counts */
	/* no burst for 1.5 s of signal (direct mode: about 8 bursts' worth, as its bursts are few) */
	if (++t->nsym - t->last_ok > (t->gate ? 2000 : 27000)) {
		static const int steps[5] = { 0, 1, -1, 2, -2 };
		t->hunt = (t->hunt + 1) % 5;
		t->dnco = -2 * M_PI * 4500.0 * steps[t->hunt] / t->fs;
		t->last_ok = t->nsym;
		t->afc = 0; t->afc_n = 0;
	}
	float complex d = s * conjf(t->prev_sym);
	t->prev_sym = s;
	float mag = cabsf(d) + 1e-12f;
	/* AFC: (pi/4-DQPSK differential)^4 = -1, its angle is 4x the per-symbol rotation */
	float complex d2 = d * d, d4 = d2 * d2;
	/* counted only on symbols inside a burst (well above the noise): 128 of them per update, however long
	   the gaps between a direct-mode radio's bursts; noise in the sum makes the estimate wander and can
	   land it on the wrong 4.5 kHz branch */
	int strong = !t->gate || (t->on && t->pfast > 0.5f * t->ppeak);
	if (strong) t->afc += -d4 / (mag * mag * mag + 1e-30f);
	if (strong && ++t->afc_n == 128) {
		float th = cargf(t->afc) / 4;                        /* rad per symbol */
		t->dnco -= th / t->sps * 0.5;
		t->afc = 0; t->afc_n = 0;
	}
	/* table 5.1: 00 +pi/4, 01 +3pi/4, 11 -3pi/4, 10 -pi/4  ->  b1 = (Im < 0), b2 = (Re < 0) */
	float s1 = -cimagf(d) / mag, s2 = -crealf(d) / mag;
	long k = t->nb;
	t->soft[k % BRING] = s1; t->hard[k % BRING] = s1 > 0;
	t->soft[(k + 1) % BRING] = s2; t->hard[(k + 1) % BRING] = s2 > 0;
	t->nb += 2;

	/* synchronization training sequence ends here? (y1 is burst bit 215, symbol aligned) */
	if (t->nb >= 300) {
		int err = 0;
		long y0 = t->nb - 38;
		for (int i = 0; i < 38 && err <= 8; i++) err += t->hard[(y0 + i) % BRING] != SYNC_Y[i];
		if (err <= 8 && t->npend < 8) {   /* loose: the BSCH 16-bit CRC rejects false hits */
			t->syncs++;
			t->pending[t->npend++] = y0 - 214;               /* bit 1 of the burst */
		}
	}
	for (int i = 0; i < t->npend; i++) {
		if (t->nb >= t->pending[i] + 510) {
			if (t->pending[i] >= 0 && t->nb - t->pending[i] < BRING - 16) decode_burst(t, t->pending[i]);
			t->pending[i--] = t->pending[--t->npend];
		}
	}

	/* normal downlink burst: training sequence n/p at burst bits 245-266 (0-based 244-265).
	 * Only scanned once the cell is known, so the scramble code is set; CRC gates false hits. */
	if (t->have_sync && t->ecc_order >= 0 && t->nb >= 266) {
		int en = 0, ep = 0;
		long n0 = t->nb - 22;
		for (int i = 0; i < 22; i++) {
			uint8_t h = t->hard[(n0 + i) % BRING];
			en += h != NORM_N[i]; ep += h != NORM_P[i];
		}
		if ((en <= 3 || ep <= 3) && t->nndb < 8) {   /* loose: SCH/F + TCH/S CRCs reject false hits */
			t->ndbpend[t->nndb++] = (n0 - 244) | (en <= 3 ? 0L : (1L << 48));  /* is_p in bit 48 */
		}
	}
	for (int i = 0; i < t->nndb; i++) {
		long st = t->ndbpend[i] & ((1L << 48) - 1); int is_p = (t->ndbpend[i] >> 48) & 1;
		if (t->nb >= st + 510) {
			if (t->nb - st < BRING - 16) decode_ndb(t, st, is_p);
			t->ndbpend[i--] = t->ndbpend[--t->nndb];
		}
	}
}

void tetra_sample(tetra *t, float complex z, tetra_emit emit, void *user)
{
	if (t->dmo) tetra_sample(t->dmo, z, emit, user);
	t->emit = emit; t->user = user;
	/* carrier correction */
	t->nco += t->dnco;
	if (t->nco > M_PI) t->nco -= 2 * M_PI; else if (t->nco < -M_PI) t->nco += 2 * M_PI;
	z *= cosf((float)t->nco) + I * sinf((float)t->nco);
	/* matched filter */
	t->xin[t->xp] = t->xin[t->xp + t->nrrc] = z;
	if (++t->xp == t->nrrc) t->xp = 0;
	float complex acc = 0;
	const float complex *x = t->xin + t->xp;
	for (int i = 0; i < t->nrrc; i++) acc += x[i] * t->rrc[i];
	t->n++;
	t->y[t->n & (YRING - 1)] = acc;
	float pa = crealf(acc) * crealf(acc) + cimagf(acc) * cimagf(acc);
	t->pfast += (pa - t->pfast) * 0.02f;
	t->ppeak = t->pfast > t->ppeak ? t->pfast : t->ppeak * 0.99999f;
	/* gate only while no base station is held: a cell's carrier is continuous, and there the old always-on
	   loops measured better (real recording call394); direct mode needs the gate to find its first burst */
	/* the floor follows dips at once and rises slowly (about 1 s): it is the noise between bursts.  Without
	   it the receiver would also train on pure noise before the first burst and its AFC can settle on a
	   wrong 4.5 kHz branch, after which no burst decodes. */
	if (t->n < 1000) ;                                   /* filters still filling */
	else if (t->pfast < t->pfloor) t->pfloor = t->pfast; else t->pfloor += (t->pfast - t->pfloor) * (float)(2.0 / t->fs);
	t->on = !t->gate || (t->pfast > 0.2f * t->ppeak && t->pfast > 4 * t->pfloor);
	/* the level and loops learn only while a signal is there (between bursts they would follow the noise) */
	if (t->on) t->pwr += (pa - t->pwr) * 0.001f;
	/* symbol strobes (Gardner timing error detector) */
	while (t->tnext <= (double)t->n - 1) {
		float complex s = yat(t, t->tnext), m = yat(t, t->tnext - t->sps / 2);
		float complex p = t->prev_sym;
		float e = crealf(conjf(m) * (s - p)) / ((t->gate ? t->pfast : t->pwr) + 1e-12f);   /* bursts: the fast level, right from the first symbols */
		symbol(t, s);
		if (e > 1) e = 1; else if (e < -1) e = -1;
		t->tnext += t->sps - (t->on ? 0.3 * e : 0);
		if (t->tnext < t->n - YRING / 2) t->tnext = t->n;    /* lost: re-anchor */
	}
}
