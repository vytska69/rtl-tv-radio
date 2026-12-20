/*
 * tetravoice - TETRA full-slot speech traffic channel (TCH/S) channel decoder.
 * From ETSI EN 300 395-2 V1.3.3 clause 5.4-5.5: two 137-bit speech frames per time slot
 * are encoded together (274 type-1 bits -> 286 type-2 -> 432 type-3/4). This recovers the
 * two speech frames from the 432 descrambled type-4 soft bits; the ACELP codec (OpenACELP)
 * then turns each 137-bit frame into 240 PCM samples. GPL-2.0-or-later.
 *
 * Air-interface encryption is applied to the type-1 bits before channel coding, so the CRC
 * here still passes on an encrypted call (the speech bits are then ciphertext).
 */
#include "tetravoice.h"
#include <string.h>

#include "tetravoice_t5.h"   /* T2MAP[274]: type-2 info bit -> (B-1)*2 + frame(A=0,B=1) */

/* mother code rate 1/3, memory 4 (16 states): G1=1+D+D2+D3+D4, G2=1+D+D3+D4, G3=1+D2+D4 */
static const int MG[3] = { 0x1F, 0x1B, 0x15 };   /* bit j = coeff of D^j (j=0..4) */

static int parity(int x) { return __builtin_parity(x); }

/* mother output i (0..2) for input bit b at register state (D1..D4 in bits 1..4), D0 = b */
static int mout(int state, int b, int i) { return parity((b | (state << 1)) & MG[i]); }

/* Build the puncturing map: for each type-3 index in a region, which mother-output index (V).
 * Region 1 (class 1): 168 type-3 from 112 type-2, P={1,2,4}, t=3, Period=6.
 * Region 2 (class 2 + parity + tail): 162 type-3 from 72 type-2, P={1,2,3,4,5,7,8,10,11}, t=9, Period=12.
 * V index is 1-based into the mother stream of 3*K2coded bits (K2coded=184). */
static int punc_V(int region, int j1 /*1-based within region*/)
{
	if (region == 0) {
		static const int P[3] = { 1, 2, 4 };
		int q = (j1 - 1) / 3;
		return 6 * q + P[(j1 - 1) % 3];                 /* 1..336 */
	} else {
		static const int P[9] = { 1, 2, 3, 4, 5, 7, 8, 10, 11 };
		int q = (j1 - 1) / 9;
		return 336 + 12 * q + P[(j1 - 1) % 9];          /* 337..552 */
	}
}

/* CRC on the 60 class-2 type-1 bits: G(X)=1+X^3+X^7 -> 7 parity bits, then an 8th overall
 * parity bit. Returns 1 if the 8 recomputed parity bits match the decoded ones. */
static int crc_ok(const uint8_t *c2 /*60 class-2 bits*/, const uint8_t *par /*8 bits*/)
{
	uint8_t reg[7] = { 0 };
	for (int i = 0; i < 60; i++) {
		int fb = c2[i] ^ reg[6];
		uint8_t nb[7];
		nb[0] = fb;
		nb[1] = reg[0];
		nb[2] = reg[1];
		nb[3] = reg[2] ^ fb;
		nb[4] = reg[3];
		nb[5] = reg[4];
		nb[6] = reg[5];
		memcpy(reg, nb, 7);
	}
	int ov = 0;
	for (int i = 0; i < 60; i++) ov ^= c2[i];
	for (int i = 0; i < 7; i++) { ov ^= reg[6 - i]; if (par[i] != reg[6 - i]) return 0; }
	return par[7] == (ov & 1);
}

/* soft Viterbi over K2 type-2 bits (3-output mother, punctured). v3[0..3*K2-1] holds soft
 * values at mother positions (positive = 1); erased positions are 0. out[K2] decoded bits. */
static void viterbi13(const float *v3, int K2, uint8_t *out)
{
	float m[16], nm[16];
	static uint8_t dec[200][16];
	for (int s = 0; s < 16; s++) m[s] = s ? -1e9f : 0;
	for (int k = 0; k < K2; k++) {
		for (int s = 0; s < 16; s++) nm[s] = -1e30f;
		for (int s = 0; s < 16; s++) {
			if (m[s] < -1e8f) continue;
			for (int b = 0; b < 2; b++) {
				float met = m[s];
				for (int i = 0; i < 3; i++) { float v = v3[3 * k + i]; met += mout(s, b, i) ? v : -v; }
				int ns = ((s << 1) | b) & 15;
				if (met > nm[ns]) { nm[ns] = met; dec[k][ns] = (uint8_t)s; }
			}
		}
		memcpy(m, nm, sizeof m);
	}
	int s = 0;                                          /* 4 tail bits force the final state to 0 */
	for (int k = K2 - 1; k >= 0; k--) { out[k] = s & 1; s = dec[k][s]; }
}

/* Decode 432 descrambled type-4 soft bits (positive = 1) into two 137-bit speech frames.
 * Returns 1 and fills frameA[137], frameB[137] (values 0/1) if the CRC passes. */
int tetra_tchs_decode(const float *type4, uint8_t *frameA, uint8_t *frameB)
{
	/* de-interleave: C3(j*18+i) = C4(i*24+j) */
	float c3[432];
	for (int i = 0; i < 18; i++)
		for (int j = 0; j < 24; j++)
			c3[j * 18 + i] = type4[i * 24 + j];

	/* class 0: first 102 type-3 bits are uncoded type-2 info bits */
	uint8_t info[274];
	for (int i = 0; i < 102; i++) info[i] = c3[i] > 0;

	/* coded part: fill the mother-stream soft array from the 330 coded type-3 bits */
	float v3[3 * 184];
	for (int i = 0; i < 3 * 184; i++) v3[i] = 0;
	for (int j = 1; j <= 168; j++) v3[punc_V(0, j) - 1] = c3[102 + (j - 1)];
	for (int j = 1; j <= 162; j++) v3[punc_V(1, j) - 1] = c3[102 + 168 + (j - 1)];

	uint8_t t2[184];
	viterbi13(v3, 184, t2);                             /* 112 class1 + 60 class2 + 8 parity + 4 tail */

	if (!crc_ok(t2 + 112, t2 + 172)) return 0;

	for (int i = 0; i < 112; i++) info[102 + i] = t2[i];       /* class 1 */
	for (int i = 0; i < 60; i++) info[214 + i] = t2[112 + i];  /* class 2 */

	/* scatter the 274 type-1 info bits into the two speech frames per table 5 / table 4 */
	for (int i = 0; i < 274; i++) {
		unsigned v = T2MAP[i];
		uint8_t *fr = (v & 1) ? frameB : frameA;
		fr[v >> 1] = info[i];
	}
	return 1;
}
