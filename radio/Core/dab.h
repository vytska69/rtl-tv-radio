/*
 * dab - DAB / DAB+ receiver (ETSI EN 300 401 transmission mode I, ETSI TS 102 563) for RTL-SDR.
 * GPL-3.0-or-later
 *
 * Fed interleaved unsigned 8-bit IQ at DAB_FS (2 048 000 S/s), in any chunk size, exactly as the
 * RTL-SDR delivers it. Does OFDM sync (null symbol, phase reference correlation, integer and
 * fractional frequency offset, sampling clock drift), D-QPSK demodulation with soft bits, the FIC
 * (Viterbi, FIB CRC, FIG 0/0 0/1 0/2 1/0 1/1 2/1) and, for one selected service, the MSC
 * sub-channel: time de-interleaving, UEP/EEP depuncturing, Viterbi, energy dispersal, then
 *   DAB+  : audio super frames (Fire code, Reed-Solomon RS(120,110)), AU CRC, HE-AAC v2,
 *   DAB   : MPEG-1/2 Audio Layer II frames,
 * and the PAD dynamic label (DLS). Decoded audio is handed out as interleaved int16 PCM.
 *
 * Threading: dab_process() runs on the receive thread; the dab_get_* functions may be called
 * from any other thread (they copy under a lock).
 */
#ifndef DAB_H
#define DAB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DAB_FS 2048000
#define DAB_MAX_SERVICES 64

typedef struct dab dab;

typedef struct {
	uint32_t sid;            /* service id (16-bit programme, 32-bit data) */
	char label[64];          /* UTF-8, trailing spaces removed */
	char short_label[32];    /* characters picked by the short-label flag field */
	int subch;               /* sub-channel id of the primary component, -1 unknown */
	int start_cu, size_cu;   /* sub-channel position in the CIF */
	int bitrate;             /* kbit/s */
	int dabplus;             /* 1 DAB+ (HE-AAC), 0 DAB (MPEG Layer II), -1 data / unknown */
	int prot_uep;            /* 1 UEP (short form), 0 EEP */
	int prot_level;          /* UEP 1..5; EEP: 1..4 (set A) or 5..8 (set B = 1-B..4-B) */
	int is_data;             /* data service (P/D = 1) or data component */
} dab_service;

typedef struct {
	int sync;                /* 0 searching, 1 OFDM frame sync, 2 FIC decoding (FIB CRCs pass) */
	double freq_offset_hz;   /* carrier offset measured (tuner error) */
	double clock_ppm;        /* sampling clock offset estimate */
	double snr_db;           /* D-QPSK MER estimate */
	double level_db;         /* signal level, dBFS */
	unsigned frames;         /* transmission frames demodulated */
	unsigned fib_ok, fib_total;
	uint16_t eid;            /* ensemble id, 0 unknown */
	char ensemble[64];       /* ensemble label, UTF-8 */
	int nservices;
	/* selected service */
	uint32_t sel_sid;
	int sel_dabplus;
	unsigned sf_total, sf_ok;        /* DAB+ super frames: seen / Fire code ok after RS */
	unsigned rs_corrected, rs_failed;/* RS: corrected bytes, uncorrectable code words */
	unsigned au_total, au_ok;        /* DAB+ AUs / DAB MP2 frames: seen / CRC (header) ok */
	unsigned audio_frames;           /* PCM frames handed out */
	int audio_rate, audio_channels;
	char audio_desc[64];             /* e.g. "HE-AAC v2 48 kHz PS" or "MP2 128 kbit/s stereo" */
	char dls[260];                   /* current dynamic label, UTF-8 */
	unsigned dls_count;              /* increments whenever the dynamic label changes */
} dab_status;

/* audio out: interleaved int16, `frames` per channel */
typedef void (*dab_audio_cb)(void *user, const int16_t *pcm, int frames, int rate, int channels);

dab *dab_new(void);
void dab_free(dab *d);
/* forget everything (after retuning to another block) */
void dab_reset(dab *d);
void dab_set_audio_cb(dab *d, dab_audio_cb cb, void *user);
/* feed interleaved u8 IQ; len in bytes */
void dab_process(dab *d, const unsigned char *iq, int len);

/* choose the service to decode (0 = none). Takes effect at the next CIF. */
void dab_select_service(dab *d, uint32_t sid);
void dab_get_status(dab *d, dab_status *s);
/* copy the audio services (and data services when with_data) known so far; returns the count */
int dab_get_services(dab *d, dab_service *out, int max, int with_data);

/* Band III channel table (5A..13F). Returns the number of channels; name/freq of index i. */
int dab_channel_count(void);
const char *dab_channel_name(int i);
uint32_t dab_channel_freq(int i);   /* Hz */

#ifdef __cplusplus
}
#endif
#endif
