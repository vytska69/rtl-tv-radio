/*
 * dvbcore - DVB-T reception with RTL2832U dongles (R820T/R828D) in user space.
 * GPL-3.0-or-later
 */
#ifndef DVBCORE_H
#define DVBCORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dvb_ctx dvb_ctx;

typedef struct {
	int index;
	char name[128];
	char manufacturer[128];
	char product[128];
	char serial[64];
} dvb_devinfo;

typedef struct {
	int locked;        /* full lock, TS flowing */
	int has_signal;    /* OFDM/TPS found (may still be too weak) */
	int strength;      /* 0..100 relative */
	double cnr;        /* dB */
	double per;        /* packet error ratio 0..1 since previous call */
	int ber;
	char modulation[8], code_rate[8], guard[8], fft[4];
	uint32_t freq, bw;
	uint64_t packets;
} dvb_signal;

typedef struct {
	uint16_t sid, onid, tsid;
	int lcn;           /* -1 if none */
	int type;          /* DVB service_type, 0 if unknown */
	int scrambled;
	int has_video, has_audio;
	char name[128];
	char provider[128];
} dvb_service;

typedef struct {
	uint16_t onid, tsid, sid, event_id;
	int64_t start;     /* unix time, UTC */
	int duration;      /* seconds */
	int content;       /* first content nibble pair (level1<<4|level2), -1 none */
	int rating;        /* parental rating age, 0 none */
	char *title;
	char *text;
} dvb_event;

typedef void (*dvb_ts_cb)(const uint8_t *data, size_t len, void *user);

int dvb_list_devices(dvb_devinfo *out, int max);
/* Windows: use the UsbDk backend instead of WinUSB (no effect elsewhere) */
void dvb_set_usbdk(int on);

/* gain_tenths_db < 0 -> automatic */
dvb_ctx *dvb_open(int index, int gain_tenths_db, int bias_tee, char *err, size_t errlen);
/* Android: open the dongle through a file descriptor from UsbDeviceConnection */
dvb_ctx *dvb_open_fd(int fd, int gain_tenths_db, int bias_tee, char *err, size_t errlen);
void dvb_close(dvb_ctx *c);
int dvb_is_alive(dvb_ctx *c);
void dvb_set_gain(dvb_ctx *c, int gain_tenths_db);
void dvb_set_bias_tee(dvb_ctx *c, int on);
/* R820T/R828D: LNA and mixer gain indexes 0..15 (manual) */
void dvb_set_lna_mix(dvb_ctx *c, int lna, int mix);

/* returns 1 when locked */
int dvb_tune(dvb_ctx *c, uint32_t freq_hz, uint32_t bw_hz, int timeout_ms);
void dvb_get_signal(dvb_ctx *c, dvb_signal *s);
/* re-run demod acquisition without retuning (after losing lock) */
/* ---- network directory ----
 * Channels of other multiplexes, learned from the strong ones: SDT "other" (names) + NIT (frequency of each
 * transport stream, logical channel numbers). Lets weak multiplexes show their channels before they are received. */
typedef struct {
	uint32_t freq, bw;        /* 0 if the NIT gave no frequency for this transport stream */
	uint16_t sid, onid, tsid;
	int lcn, type, scrambled;
	char name[128], provider[128];
} dvb_netsvc;
/* returns the number of services copied (all transport streams heard so far, kept across tunes) */
int dvb_get_network(dvb_ctx *c, dvb_netsvc *out, int max);
/* number of transport streams with a known frequency */
int dvb_network_muxes(dvb_ctx *c, uint32_t *freq, uint32_t *bw, int max);

/* ---- signal boost ----
 * Per-multiplex receiver settings found by dvb_boost(): tuner gain stages, image rejection trim, LO offset
 * (moves the signal inside the IF filter / away from spurs), IF filter shape and demodulator loops.
 * It cannot add signal; it removes what the receiver itself adds (overload, image, spurs, neighbours). */
typedef struct {
	int valid;
	int lna, mix, vga, lo, lpf, filtcal, hpf, filtgain, imrph, imrgn, dagc, trkp, trki, crthd;
	int inc, cci, aci, lg3;   /* impulse-noise / co-channel / adjacent-channel cancellers, AAGC loop gain 3 */
	double cnr_before, per_before, cnr_after, per_after;
} dvb_tuning;
#define DVB_TUNING_NKNOBS 18
/* settings used by the following dvb_tune() calls; NULL or !valid = normal settings (user gain) */
void dvb_set_tuning(dvb_ctx *c, const dvb_tuning *t);
typedef void (*dvb_boost_cb)(void *user, int percent);
/* optimise the receiver for freq/bw (takes 1–4 minutes). Returns 1 = improved (out valid),
   0 = nothing better found, -1 = cancelled / no signal. Leaves the result applied when improved. */
int dvb_boost(dvb_ctx *c, uint32_t freq, uint32_t bw, dvb_tuning *out, volatile int *cancel, dvb_boost_cb cb, void *user);

/* experimental (signal lab): LO offset tuning, raw tuner/demodulator register access */
int dvb_tune_offset(dvb_ctx *c, uint32_t freq, uint32_t bw, int32_t lo_off, int timeout_ms);
int dvb_tuner_reg(dvb_ctx *c, int reg, int val, int mask);       /* val < 0: read */
int dvb_demod_field(dvb_ctx *c, int addr, int msb, int lsb, int val); /* val < 0: read */
/* research: dump every received TS packet (also damaged ones) to a file; NULL stops */
int dvb_raw_dump(dvb_ctx *c, const char *path);
void dvb_restart_acquisition(dvb_ctx *c);
/* Energy of a channel above the receiver noise in dB, measured in SDR mode (~1 s; the TS stream pauses, then the
 * receiver is back in DVB-T mode on its frequency). Works also when the multiplex is too weak for DVB-T lock. */
int dvb_channel_energy(dvb_ctx *c, uint32_t freq, uint32_t bw, double *above_db);

/* ---- frequency (crystal) correction ---- */
int dvb_get_ppm(dvb_ctx *c);
void dvb_set_ppm(dvb_ctx *c, int ppm);
/* Measure the crystal error on a strong multiplex and apply it as ppm. Returns 1 ok (*ppm_out set),
 * -1 no lock / cancelled. Takes ~30 s; reports 0..100 through cb. */
int dvb_calibrate_ppm(dvb_ctx *c, uint32_t freq, uint32_t bw, int *ppm_out,
                      volatile int *cancel, dvb_boost_cb cb, void *user);

/* waits until PAT+SDT (and PMTs) are complete or timeout; returns number of services */
int dvb_wait_services(dvb_ctx *c, int timeout_ms);
int dvb_get_services(dvb_ctx *c, dvb_service *out, int max);

/* forward one program as a single-program TS; sid < 0 stops */
void dvb_select_service(dvb_ctx *c, int sid, dvb_ts_cb cb, void *user);
int dvb_record_start(dvb_ctx *c, const char *path);
void dvb_record_stop(dvb_ctx *c);
int dvb_is_recording(dvb_ctx *c);

/* EPG: version increments whenever events change */
unsigned dvb_epg_version(dvb_ctx *c);
int dvb_epg_snapshot(dvb_ctx *c, dvb_event **out);
void dvb_epg_free(dvb_event *ev, int n);
/* number of EIT sections received so far (used to know when EPG collection settled) */
unsigned dvb_epg_sections(dvb_ctx *c);

int64_t dvb_stream_time(dvb_ctx *c); /* from TDT/TOT, 0 if unknown */

#ifdef __cplusplus
}
#endif
#endif
