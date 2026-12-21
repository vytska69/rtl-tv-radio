/*
 * lte - LTE downlink cell scanner for RTL-SDR (broadcast cell information only). GPL-3.0-or-later
 *
 * Works on the central 1.08 MHz (6 resource blocks) of an LTE carrier sampled at 1.92 MS/s
 * (FFT 128), independently implemented from 3GPP TS 36.211 / 36.212 / 36.331:
 *   PSS (3 Zadoff-Chu roots, decimated correlation over 5 ms periods)
 *   -> SSS (physical cell id, 10 ms frame timing, normal/extended CP, FDD/TDD)
 *   -> cell reference signals: channel estimate on the central 72 subcarriers, RSRP/RSRQ/SINR
 *   -> PBCH (QPSK, PCI scrambling, SFBC 1/2/4 ports, rate-matching recovery, tail-biting
 *      Viterbi K=7 r=1/3, CRC-16 with antenna-port mask) -> MIB (bandwidth, PHICH, SFN).
 * It never touches anything addressed to a user (no PDCCH/RNTI, no paging, no traffic).
 */
#ifndef LTE_H
#define LTE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LTE_FS 1920000          /* device sample rate this decoder wants */
#define LTE_MAX_CELLS 16

typedef struct {
	int pci;                /* physical cell id 0..503 */
	int nid1, nid2;         /* pci = 3*nid1 + nid2 */
	int ext_cp;             /* 1 = extended cyclic prefix */
	int tdd;                /* 1 = TDD frame structure, 0 = FDD */
	double freq_hz;         /* carrier centre: tuned frequency + digital offset */
	int earfcn, band;       /* derived from freq_hz (0 if unknown) */
	double cfo_hz;          /* measured carrier offset vs. freq_hz */
	double pss_db;          /* PSS correlation peak over correlation floor, dB */
	double sss_q;           /* SSS coherence 0..1 (noise ~0.2, cells are accepted from 0.45) */
	double rsrp_dbfs;       /* reference-signal received power per RE, dB rel. ADC full scale (not dBm) */
	double rsrq_db;         /* RSRQ estimate on the central 6 RBs, dB */
	double sinr_db;         /* CRS SINR estimate, dB */
	int mib_ok;             /* the fields below are valid */
	int n_rb;               /* 6/15/25/50/75/100 resource blocks */
	double bw_mhz;          /* 1.4/3/5/10/15/20 */
	int ports;              /* PBCH antenna ports 1/2/4 (from the CRC mask) */
	int phich_ext;          /* PHICH duration: 0 normal, 1 extended */
	int phich_ng;           /* PHICH resource Ng: 0=1/6, 1=1/2, 2=1, 3=2 */
	int sfn;                /* system frame number 0..1023 of the last decoded MIB */
	unsigned mib_count;     /* MIBs decoded with valid CRC */
	unsigned seen;          /* analysis blocks in which the cell was detected */
	double t_last;          /* stream time (s) of the last detection */
} lte_cell;

typedef struct lte lte;
/* Called whenever a cell is new, gets its first MIB, or its MIB/levels change notably. */
typedef void (*lte_emit)(void *user, const lte_cell *c);

lte *lte_new(void);
void lte_free(lte *l);
/* Forget all cells (call after retuning). tuned_hz is used for freq/EARFCN reporting. */
void lte_reset(lte *l, double tuned_hz);
/* Digital frequency offsets (Hz, relative to the tuned frequency) to try; default {0}.
   For band scanning use multiples of 100 kHz within +-300 kHz. n <= 8. */
void lte_set_offsets(lte *l, const int *hz, int n);
/* Analyse 1 of every 'duty' 30 ms blocks (default 1 = all). CPU vs. update-rate tradeoff. */
void lte_set_duty(lte *l, int duty);
/* Feed interleaved unsigned 8-bit IQ at LTE_FS. */
void lte_process(lte *l, const unsigned char *iq, int len, lte_emit emit, void *user);
/* Snapshot of the current cell table, strongest first. */
int lte_cells(lte *l, lte_cell *out, int max);

/* Offline helper: analyse a complex float buffer (1.92 MS/s, I/Q interleaved, |x|<=1)
   at one digital offset; fills out[] and returns the number of cells found. */
int lte_analyse(const float *iq, int nsamp, double tuned_hz, int offset_hz, lte_cell *out, int max);

/* Band helpers (downlink). Returns 0 if f is not in a known band. */
int lte_earfcn(double f_hz, int *band);
double lte_earfcn_hz(int earfcn);
/* Tuning plan for scanning a band reachable by the RTL-SDR (20, 8, 28, 7x..). Fills tune[]
   (Hz) for steps of 600 kHz; with offsets {-300k..+200k} every 100 kHz raster point is covered.
   Returns the count (<= max), 0 if the band is unknown or outside the tuner range. */
int lte_scan_plan(int band, uint32_t *tune, int max);
extern const int lte_scan_offsets[6];

#ifdef __cplusplus
}
#endif
#endif
