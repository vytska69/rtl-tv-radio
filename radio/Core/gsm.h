/*
 * gsm - GSM-900 downlink cell scanner (broadcast identity only). GPL-3.0-or-later
 * Written from the 3GPP specifications (TS 45.002, 45.003, 44.018); no third-party decoder code.
 *
 * What it reads: the BCCH carrier's FCCH (frequency correction) and SCH (BSIC, frame number),
 * then the BCCH System Information messages SI1/SI2/SI2bis/SI2ter/SI3/SI4: country and network
 * code, location area, cell identity, neighbour carriers and the broadcast cell options.
 * What it does NOT read, by design: the CCCH (paging, access grants) and every dedicated
 * channel. Those bursts are never demodulated, so no subscriber identity, assignment, SMS or
 * call can come out of this decoder.
 *
 * Input: raw interleaved unsigned 8-bit IQ at GSM_FS (as the RTL-SDR delivers it). The carrier
 * may sit anywhere within about +-400 kHz of DC (lo_offset_hz); the decoder mixes it down,
 * applies a 90 kHz channel filter and snaps to the nearest 200 kHz GSM channel itself.
 */
#ifndef GSM_H
#define GSM_H

#include "sdrcore.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GSM_FS 1083333            /* device sample rate: 4 samples per GSM bit (270.833 kbit/s) */

typedef struct gsm gsm;
typedef void (*gsm_emit)(void *user, const sdr_item *it);

/* freq_hz: tuned frequency; lo_offset_hz: the tuner LO sits at freq_hz - lo_offset_hz, so the
   carrier appears at +lo_offset_hz in the IQ (sdrcore's c->off). The decoder snaps freq_hz to the
   nearest 200 kHz GSM channel and measures the remaining tuner error on the FCCH (+-12 kHz). */
gsm *gsm_new(uint32_t freq_hz, int lo_offset_hz);
void gsm_free(gsm *g);
/* Feed raw u8 IQ (any length, any split). Calls emit for each new / changed cell report. */
void gsm_process(gsm *g, const unsigned char *iq, int len, gsm_emit emit, void *user);

/* ---- cell report as structured data (also encoded into sdr_item, see below) ---- */
typedef struct {
	int arfcn;                    /* channel of the tuned carrier */
	uint32_t freq_hz;
	int bsic;                     /* -1 until an SCH was decoded; NCC = bsic>>3, BCC = bsic&7 */
	long fn;                      /* last frame number */
	int mcc, mnc, mnc_digits;     /* -1 until SI3/SI4 */
	int lac, ci;                  /* -1 until known (CI only in SI3) */
	float level_dbfs;             /* average SCH burst power */
	float snr_db;                 /* rough estimate from the channel fit */
	float cfo_hz;                 /* measured carrier offset (tuner error) */
	/* broadcast cell options (SI3/SI4), -1 = unknown */
	int barred, reest_allowed, emergency_allowed, att, dtx, pwrc;
	int rxlev_min_dbm, ms_txpwr_max, t3212_min, radio_link_timeout, ccch_conf, bs_ag_blks_res, bs_pa_mfrms;
	int ncc_permitted;            /* SI2 bitmap, -1 unknown */
	int gprs;                     /* SI13 seen on BCCH: 1, else 0 */
	int si2q;                     /* SI2quater (3G/4G neighbours) broadcast: 1 (contents not decoded) */
	unsigned si_seen;             /* bit per message: 1 SI1, 2 SI2, 4 SI2bis, 8 SI2ter, 16 SI3, 32 SI4, 64 SI13, 128 SI2quater */
	int n_cell_alloc; uint16_t cell_alloc[64];  /* SI1: this cell's own carriers */
	int n_neigh; uint16_t neigh[64];            /* SI2 + SI2bis + SI2ter: neighbour BCCH carriers */
	unsigned sch_ok, sch_bad, bcch_ok, bcch_bad, syncs;
} gsm_cell;

/* Snapshot of the current cell (valid = 1 once an SCH has been decoded since the last sync). */
int gsm_get_cell(const gsm *g, gsm_cell *out);

/* sdr_item for a cell (kind = SDR_IT_CELL, 6 in the proposed sdrcore.h):
   id    = arfcn | bsic << 16
   title = "246-02 LAC 23 CI 1415" (or "ARFCN 1005 BSIC 18" before SI3)
   text  = machine-readable "key=value;" list for the app to localise:
           a=ARFCN f=kHz b=BSIC m=MCC n=MNC(with leading zeros) l=LAC c=CI r=level dBFS q=SNR dB o=offset Hz
           x=flags(hex: 1 barred, 2 re-establishment allowed, 4 emergency calls allowed, 8 IMSI attach,
             10 power control, 20 GPRS, 40 SI2quater present, 80 DTX may/shall be used by phones)
           p=rxlev_min_dbm,ms_txpwr_max,t3212_min,radio_link_timeout
           nb=neighbour ARFCNs comma separated ("+N" when truncated)
   v1 = level dBFS, v2 = SNR dB, v3 = carrier frequency Hz. flags bit1 = identity (MCC/MNC/LAC) known. */

/* ---- band scan helpers ---- */
uint32_t gsm_arfcn_to_hz(int arfcn);      /* downlink Hz; 0 for an unknown ARFCN */
int gsm_hz_to_arfcn(uint32_t hz);         /* nearest GSM-900 / E-GSM ARFCN, -1 if outside 921-960 MHz (921-925: GSM-R) */
/* LO centres that cover every GSM-900 + E-GSM channel (ARFCN 975-1023, 0-124) with gsm_scan_block's
   +-400 kHz reach. Returns the count (35). */
int gsm_scan_plan(uint32_t *centres, int max);

typedef struct {
	int arfcn;
	uint32_t freq_hz;
	int fcch_bursts;              /* FCCH bursts seen in the block (about 1 per 46 ms on a BCCH) */
	float level_dbfs;             /* channel power */
	float tone_frac;              /* best FCCH tone energy fraction (0..1) */
	float cfo_hz;                 /* tone offset from nominal (tuner error) */
} gsm_carrier;

/* Look for BCCH carriers (FCCH tone bursts) in one capture of raw u8 IQ at GSM_FS centred on
   centre_hz: every 200 kHz channel within +-400 kHz is checked. Use >= 0.15 s of samples
   (>= 3 FCCH periods). Returns the number of carriers written to out. */
int gsm_scan_block(const unsigned char *iq, int len, uint32_t centre_hz, gsm_carrier *out, int max);

#ifdef __cplusplus
}
#endif
#endif
