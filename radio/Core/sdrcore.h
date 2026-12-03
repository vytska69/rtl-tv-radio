/*
 * sdrcore - general radio receiver for RTL-SDR: WFM (stereo + RDS), NFM, AM, SSB, CW,
 * live spectrum and wide spectrum sweeps. GPL-2.0-or-later
 */
#ifndef SDRCORE_H
#define SDRCORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sdr_ctx sdr_ctx;

enum { SDR_WFM = 0, SDR_NFM = 1, SDR_AM = 2, SDR_USB = 3, SDR_LSB = 4, SDR_CW = 5 };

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
void sdr_set_adaptive_fm(sdr_ctx *c, int on);          /* FM: auto bandwidth, stereo blend, high-cut */
void sdr_set_fm_eq(sdr_ctx *c, int on);                /* FM: adaptive channel equalizer (CMA) against multipath */
void sdr_set_fm_ims(sdr_ctx *c, int on);               /* FM: multipath-driven stereo blend and high-cut */
void sdr_set_softmute(sdr_ctx *c, int on);             /* FM: lower the volume of noisy, weak signals */
int sdr_fm_bandwidth(sdr_ctx *c);                      /* current WFM IF bandwidth, Hz */
/* blocking: try tuner gains and keep the one with the best SNR (penalising overload); returns tenths of dB */
int sdr_optimize_gain(sdr_ctx *c, volatile int *cancel);

void sdr_get_status(sdr_ctx *c, sdr_status *s);
void sdr_get_rds(sdr_ctx *c, sdr_rds *r);
/* live spectrum around the tuned frequency (1.92 MHz span), dBFS, n <= 2048 bins */
int sdr_get_spectrum(sdr_ctx *c, float *out, int n, double *span_hz);

int sdr_record_start(sdr_ctx *c, const char *wav_path);
void sdr_record_stop(sdr_ctx *c);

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
#endif
