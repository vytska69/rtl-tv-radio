/*
 * sdrcore - general radio receiver for RTL-SDR: WFM (stereo + RDS), NFM, AM, SSB, CW,
 * live spectrum and wide spectrum sweeps. GPL-3.0-or-later
 */
#ifndef SDRCORE_H
#define SDRCORE_H

#include <stdint.h>
#include <stddef.h>
#include "lte.h"
#include "dab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sdr_ctx sdr_ctx;

/* Analog listening modes and digital decoders share one list. 0..5 are the analog modes
   (audio out); 6+ are digital decoders that produce decoded items instead of (or besides)
   audio. A decoder may run on the normal 1.92 MS/s chain or ask for its own sample rate. */
enum {
	SDR_WFM = 0, SDR_NFM = 1, SDR_AM = 2, SDR_USB = 3, SDR_LSB = 4, SDR_CW = 5,
	SDR_ADSB = 6,            /* 1090 MHz Mode S / ADS-B: aircraft (raw 2 MS/s path) */
	SDR_AIS = 7,             /* 162 MHz GMSK: ships (narrowband digital path) */
	SDR_POCSAG = 8,          /* POCSAG pagers (narrowband digital path) */
	SDR_ACARS = 9,           /* VHF ACARS aircraft datalink (narrowband digital path) */
	SDR_APRS = 10,           /* APRS / AX.25 packet (narrowband digital path) */
	SDR_ISM = 11,            /* 433/868 MHz ISM devices: sensors, remotes (narrowband digital path) */
	SDR_TETRA = 12,          /* TETRA base station identity and services (no traffic, no speech) */
	SDR_LRPT = 13,           /* Meteor-M LRPT weather satellite images (137.1 / 137.9 MHz) */
	SDR_DMR = 14,            /* DMR signalling: colour code, slots, call IDs, encryption status (no speech) */
	SDR_SONDE = 15,          /* Vaisala RS41 radiosondes (weather balloons), 400-406 MHz */
	SDR_GSM = 16,            /* GSM-900 cell scanner: broadcast cell identity only (raw 1.083 MS/s path) */
	SDR_DAB = 17,            /* DAB / DAB+ digital radio, Band III 174-240 MHz (raw 2.048 MS/s path, audio out) */
	SDR_LTE = 18,            /* LTE cell scanner: cell id, bandwidth, SFN, signal quality (raw 1.92 MS/s, broadcast PSS/SSS/PBCH only) */
	SDR_MODE_COUNT
};

/* Kinds of decoded item (sdr_item.kind). */
enum {
	SDR_IT_LOG = 0,          /* plain text line (text log) */
	SDR_IT_AIRCRAFT = 1,     /* ADS-B: id = ICAO address */
	SDR_IT_SHIP = 2,         /* AIS: id = MMSI */
	SDR_IT_PAGER = 3,        /* POCSAG: id = capcode; text = message */
	SDR_IT_SENSOR = 4,       /* ISM sensor reading: title = device, v1 = temp C, v2 = humidity % (-1 none) */
	SDR_IT_SONDE = 5,        /* radiosonde: title = serial, v1 = altitude m, v2 = horizontal speed m/s, v3 = climb m/s */
	SDR_IT_CELL = 6          /* mobile cell, flags bits 8..11 = technology (0 GSM, 4 LTE; LTE: id = EARFCN << 9 | PCI, v1 RSRP dBFS, v2 RSRQ, v3 SINR). GSM cell: id = arfcn | bsic << 16, text = "key=value;" list (see gsm.h), v1 = level dBFS, v2 = SNR dB, v3 = Hz */
};

/* One decoded thing surfaced to the app. The app keys live objects by (kind, id) and merges
   updates; fields that are unknown in a given update are left at 0 / empty. */
typedef struct {
	double t;                /* unix seconds when decoded */
	int kind;                /* SDR_IT_* */
	uint32_t id;             /* protocol id (ICAO for aircraft), 0 if none */
	int flags;               /* bit0: lat/lon valid; decoder-specific above that */
	char title[32];          /* short label: callsign / flight / tail */
	char text[192];          /* human-readable summary line */
	double lat, lon;         /* position, valid only if flags&1 */
	double v1, v2, v3;       /* kind-specific: aircraft = altitude ft, ground speed kt, track deg */
} sdr_item;

typedef struct {
	double level_db;     /* channel power, dB relative to full scale */
	double snr_db;       /* channel peak over spectrum noise floor */
	double noise_db;
	int stereo;          /* pilot locked and stereo enabled */
	int squelch_open;
	int overload;        /* ADC clipping seen */
	uint32_t freq;
	int mode;
	/* FM quality readings (TEF6686 style) */
	double multipath;    /* 0..100 %: amplitude fluctuation of the FM carrier (WAM) */
	double usn;          /* 0..100 %: ultrasonic noise in the MPX above 70 kHz */
	double offset_khz;   /* carrier offset from the tuned frequency */
	int fm_bw;           /* current FM IF bandwidth, Hz */
	double audio_q;      /* FM audio quality, dB (noise in the empty 16-18.5 kHz MPX gap vs full deviation) */
	double stereo_pct;   /* 0..100: how much stereo is let through by the blend */
	double gain_db;      /* gain chosen by the automatic gain control, -1 when manual */
} sdr_status;

typedef struct {
	int synced;
	unsigned groups, bad_blocks;
	int has_pi;
	uint16_t pi;
	int pty, tp, ta, ms;
	char ps[64];          /* UTF-8, complete PS (8 chars) or empty */
	char ps_partial[64];
	char rt[512];         /* UTF-8 radiotext */
	int has_ct;
	int ct_year, ct_month, ct_day, ct_hour, ct_min, ct_offset_half_hours;
	int af[25];           /* kHz */
	int naf;
} sdr_rds;

typedef void (*sdr_progress_cb)(double fraction, void *user);

int sdr_device_count(void);
sdr_ctx *sdr_open(int index, char *err, size_t errlen);
sdr_ctx *sdr_open_fd(int fd, char *err, size_t errlen);   /* Android USB host */
void sdr_close(sdr_ctx *c);
int sdr_alive(sdr_ctx *c);
void sdr_set_gain(sdr_ctx *c, int tenths_db);   /* < 0 automatic */
void sdr_set_bias_tee(sdr_ctx *c, int on);
void sdr_set_ppm(sdr_ctx *c, int ppm);

void sdr_tune(sdr_ctx *c, uint32_t freq_hz);
uint32_t sdr_freq(sdr_ctx *c);
void sdr_set_mode(sdr_ctx *c, int mode, int bandwidth_hz); /* bandwidth 0 = default for mode */
void sdr_set_volume(sdr_ctx *c, float v);
void sdr_set_muted(sdr_ctx *c, int muted);
void sdr_set_squelch(sdr_ctx *c, double snr_db);   /* <= 0 off */
void sdr_set_stereo(sdr_ctx *c, int on);
void sdr_set_deemphasis(sdr_ctx *c, int microseconds); /* 50 Europe, 75 Americas, 0 off */
void sdr_reset_rds(sdr_ctx *c);

/* receiver DSP (software "boost") */
void sdr_set_noise_reduction(sdr_ctx *c, int level);   /* 0 off .. 3 high (AM/SSB/NFM/CW) */
void sdr_set_noise_blanker(sdr_ctx *c, int on);        /* impulse noise blanker (AM/SSB/NFM/CW) */
void sdr_set_sync_am(sdr_ctx *c, int on);              /* synchronous AM detector */
void sdr_set_auto_notch(sdr_ctx *c, int on);           /* remove heterodyne whistles (AM/SSB/CW) */
void sdr_set_am_sideband(sdr_ctx *c, int sb);          /* SAM: 0 both, 1 upper, 2 lower sideband */
void sdr_set_adaptive_fm(sdr_ctx *c, int on);          /* FM: auto bandwidth, stereo blend, high-cut */
void sdr_set_fm_eq(sdr_ctx *c, int on);                /* FM: adaptive channel equalizer (CMA) against multipath */
void sdr_set_fm_ims(sdr_ctx *c, int on);               /* FM: multipath-driven stereo blend and high-cut */
void sdr_set_softmute(sdr_ctx *c, int on);             /* FM: lower the volume of noisy, weak signals */
void sdr_set_fm_hiss(sdr_ctx *c, int level);           /* FM hiss control: 0 off, 1 normal, 2 strong (quality-driven stereo blend, high blend, high-cut) */
double sdr_fm_quality(sdr_ctx *c);
int sdr_fm_bandwidth(sdr_ctx *c);                      /* current WFM IF bandwidth, Hz */
/* blocking: try tuner gains and keep the one with the best SNR (penalising overload); returns tenths of dB */
int sdr_optimize_gain(sdr_ctx *c, volatile int *cancel);

void sdr_get_status(sdr_ctx *c, sdr_status *s);
void sdr_get_rds(sdr_ctx *c, sdr_rds *r);

/* Drain decoded items from the active digital decoder into out[0..max-1]; returns the count.
   Call it regularly (e.g. from the UI poll); the internal queue holds a few hundred and drops
   the oldest when the reader falls behind. */
int sdr_poll_items(sdr_ctx *c, sdr_item *out, int max);
/* 1 if the mode is a digital decoder (produces items), 0 if it is an analog listening mode. */
int sdr_mode_is_decoder(int mode);
/* Suggested centre frequency (Hz) for a decoder's fixed band, or 0 if it has none (e.g. ADS-B -> 1090 MHz). */
uint32_t sdr_mode_home_freq(int mode);
/* LTE mode: current cell table (strongest first, identity-decoded cells first); returns the count. */
int sdr_lte_cells(sdr_ctx *c, lte_cell *out, int max);
/* live spectrum around the tuned frequency (1.92 MHz span), dBFS, n <= 2048 bins */
int sdr_get_spectrum(sdr_ctx *c, float *out, int n, double *span_hz);

int sdr_record_start(sdr_ctx *c, const char *wav_path);
void sdr_record_stop(sdr_ctx *c);

/* GSM-900 band scan (blocking, ~10 s, audio pauses): steps the LO over 925-960 MHz at 1.083 MS/s and lists
   the BCCH carriers (FCCH tone bursts seen). Returns the count; fields: ARFCN, Hz, level dBFS, bursts seen. */
typedef struct { int arfcn; uint32_t freq; float level_db; int bursts; } sdr_gsm_hit;
int sdr_scan_gsm(sdr_ctx *c, sdr_gsm_hit *out, int max_out, volatile int *cancel, sdr_progress_cb cb, void *user);

/* Blocking wideband sweep (audio pauses). Allocates *out (free with sdr_free). Returns bin count. */
int sdr_sweep(sdr_ctx *c, double start_hz, double stop_hz, double resolution_hz, float **out,
	double *first_bin_hz, double *bin_hz, volatile int *cancel, sdr_progress_cb cb, void *user);
void sdr_free(void *p);

/* copy of the demodulated audio (48 kHz stereo, signed 16-bit, before the volume control) written to fd
   (non-blocking; dropped when the reader is behind). fd < 0 = off. Used to stream to the iPhone. */
void sdr_set_audio_tap(sdr_ctx *c, int fd);

#ifdef __cplusplus
}
#endif
/* DAB (SDR_DAB). Tune to a block centre (dab_channel_freq); the decoder syncs, reads the FIC and plays
   the selected service. sdr_dab_status returns 0 (and zeroes *s) when DAB is not running. */
int sdr_dab_status(sdr_ctx *c, dab_status *s);
int sdr_dab_services(sdr_ctx *c, dab_service *out, int max);   /* audio services of the tuned ensemble */
void sdr_dab_select(sdr_ctx *c, uint32_t sid);                  /* 0 = none; kept across retunes */

/* Weather satellite image (SDR_LRPT). Channel 0..2: returns the image width (0 if the channel
   is empty) and fills the instrument channel id (APID 64..69) and the number of pixel rows. */
int sdr_image_info(sdr_ctx *c, int ch, int *apid, int *rows);
/* copy up to max_rows rows of 8-bit grey pixels; returns rows copied */
int sdr_image_copy(sdr_ctx *c, int ch, uint8_t *dst, int max_rows);

#endif
