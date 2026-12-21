/*
 * ism433 - runs the rtl_433 device decoders on the ISM channel. GPL-3.0-or-later
 *
 * The package flow (AM/FM demod, auto level, envelope + four FSK pulse detectors, decoder
 * dispatch by priority) follows rtl_433's src/r_flow.c and src/r_api.c by Benjamin Larsson,
 * Christian Zuckschwerdt and contributors (GPL-3.0-or-later); the detectors, slicers and all
 * device decoders are the unmodified rtl_433 sources in Vendor/rtl_433.
 */
#include "ism433.h"
#include "r_device.h"
#include "rtl_433_devices.h"
#include "pulse_detect.h"
#include "pulse_detect_fsk.h"
#include "pulse_slicer.h"
#include "baseband.h"
#include "data.h"
#include "logger.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <limits.h>
#include <time.h>

#define BLK 4096

struct ism433 {
	uint32_t freq, rate;
	/* input block (CU8 like a dongle, so rtl_433's default amplitude path applies) */
	uint8_t iq[2 * BLK];
	unsigned n;
	/* demod buffers */
	uint16_t temp[BLK];
	int16_t am[BLK], fm[BLK];
	filter_state_t lp;
	demodfm_state_t fmst;
	/* detectors */
	pulse_detect_t *pd;
	pulse_detect_fsk_t fsk[FSK_PULSE_DETECTOR_COUNT];
	pulse_data_t pulses, fsk_pulses, fsk_all[FSK_PULSE_DETECTOR_COUNT];
	unsigned fsk_ready;
	int fsk_rejected;
	uint64_t pos;
	float min_level, min_level_auto, noise_level;
	/* decoders */
	r_device **devs;
	unsigned ndev;
	/* output */
	ism433_emit emit;
	void *user;
	unsigned events;
	double last_t;
	char last[192];
	double last_same;
};

static void quiet_log(log_level_t level, char const *src, char const *msg, void *u) { (void)level; (void)src; (void)msg; (void)u; }
static void dev_log(r_device *d, int level, data_t *data) { (void)d; (void)level; (void)data; }

/* ------------------------------------------------------------ output */

static int str_eq(const char *a, const char *b) { return a && b && !strcmp(a, b); }

static int fmt_value(const data_t *d, char *out, size_t sz)
{
	switch (d->type) {
	case DATA_INT:
		if (d->format) return snprintf(out, sz, d->format, d->value.v_int);
		return snprintf(out, sz, "%d", d->value.v_int);
	case DATA_DOUBLE:
		if (d->format) return snprintf(out, sz, d->format, d->value.v_dbl);
		return snprintf(out, sz, "%.3g", d->value.v_dbl);
	case DATA_STRING:
		if (d->format) return snprintf(out, sz, d->format, (const char *)d->value.v_ptr);
		return snprintf(out, sz, "%s", (const char *)d->value.v_ptr);
	default:
		return 0;
	}
}

static double num(const data_t *d)
{
	if (d->type == DATA_INT) return d->value.v_int;
	if (d->type == DATA_DOUBLE) return d->value.v_dbl;
	if (d->type == DATA_STRING) return atof((const char *)d->value.v_ptr);
	return NAN;
}

static uint32_t hash_str(const char *s)
{
	uint32_t h = 2166136261u;
	while (s && *s) { h ^= (uint8_t)*s++; h *= 16777619u; }
	return h;
}

static void dev_output(r_device *dev, data_t *data)
{
	ism433 *s = dev->output_ctx;
	char model[64];
	snprintf(model, sizeof model, "%s", dev->name ? dev->name : "");
	char id[48] = "", chan[16] = "", text[192];
	double temp = NAN, hum = -1;
	int o = 0, sensor = 0;
	for (data_t *d = data; d; d = d->next) {
		if (str_eq(d->key, "model") && d->type == DATA_STRING) snprintf(model, sizeof model, "%s", (const char *)d->value.v_ptr);
		else if (str_eq(d->key, "id")) fmt_value(d, id, sizeof id);
		else if (str_eq(d->key, "channel")) fmt_value(d, chan, sizeof chan);
		else if (str_eq(d->key, "temperature_C")) { temp = num(d); sensor = 1; }
		else if (str_eq(d->key, "temperature_F") && isnan(temp)) { temp = (num(d) - 32) / 1.8; sensor = 1; }
		else if (str_eq(d->key, "humidity")) { hum = num(d); sensor = 1; }
	}
#define CLAMP_O() do { if (o < 0) o = 0; if (o > (int)sizeof text - 1) o = (int)sizeof text - 1; } while (0)
	o = snprintf(text, sizeof text, "%s", model); CLAMP_O();
	if (*id) { o += snprintf(text + o, sizeof text - o, " id %s", id); CLAMP_O(); }
	if (*chan) { o += snprintf(text + o, sizeof text - o, " ch %s", chan); CLAMP_O(); }
	for (data_t *d = data; d && o < (int)sizeof text - 8; d = d->next) {
		if (str_eq(d->key, "model") || str_eq(d->key, "id") || str_eq(d->key, "channel") || str_eq(d->key, "mic")) continue;
		if (d->type != DATA_INT && d->type != DATA_DOUBLE && d->type != DATA_STRING) continue;
		char v[64];
		if (fmt_value(d, v, sizeof v) <= 0) continue;
		const char *k = d->pretty_key && *d->pretty_key ? d->pretty_key : d->key;
		o += snprintf(text + o, sizeof text - o, ", %s %s", k, v);
		CLAMP_O();
	}
#undef CLAMP_O
	data_free(data);

	double now = (double)time(NULL);
	s->events++;
	s->last_t = now;
	if (!strcmp(text, s->last) && now - s->last_same < 3) return;    /* devices repeat each message */
	snprintf(s->last, sizeof s->last, "%s", text);
	s->last_same = now;

	sdr_item it; memset(&it, 0, sizeof it);
	it.t = now;
	it.kind = sensor ? SDR_IT_SENSOR : SDR_IT_LOG;
	char key[96];
	snprintf(key, sizeof key, "%s|%s|%s", model, id, chan);
	it.id = hash_str(key);
	if (*chan) snprintf(it.title, sizeof it.title, "%s %s ch%s", model, id, chan);
	else if (*id) snprintf(it.title, sizeof it.title, "%s %s", model, id);
	else snprintf(it.title, sizeof it.title, "%s", model);
	snprintf(it.text, sizeof it.text, "%s", text);
	it.v1 = isnan(temp) ? -999 : temp;
	it.v2 = hum;
	it.v3 = (double)s->freq;
	if (s->emit) s->emit(s->user, &it);
}

/* ------------------------------------------------------------ setup */

ism433 *ism433_new(uint32_t freq, double fs)
{
	static int once;
	if (!once) { once = 1; r_logger_set_log_handler(quiet_log, NULL); baseband_init(); }
	ism433 *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->freq = freq;
	s->rate = (uint32_t)lround(fs);
	s->min_level = -12.1442f;              /* rtl_433 defaults */
	s->pd = pulse_detect_create();
	if (!s->pd) { free(s); return NULL; }
	pulse_detect_set_levels(s->pd, 0, 0.0f, s->min_level, 9.0f, LOG_WARNING);
	for (unsigned i = 0; i < FSK_PULSE_DETECTOR_COUNT; i++) pulse_detect_fsk_init(&s->fsk[i]);

	static r_device const *const all[] = {
#define DECL(name) &name,
		DEVICES
#undef DECL
	};
	unsigned n = sizeof all / sizeof *all;
	s->devs = calloc(n, sizeof *s->devs);
	for (unsigned i = 0; i < n; i++) {
		r_device const *t = all[i];
		if (t->disabled) continue;                     /* same default set as rtl_433 */
		if (t->modulation >= LORA_DEMOD_MIN_VAL) continue;
		r_device *p;
		if (t->create_fn) p = t->create_fn(NULL);
		else { p = malloc(sizeof *p); if (p) *p = *t; }
		if (!p) continue;
		p->protocol_num = i + 1;
		p->log_fn = dev_log;
		p->output_fn = dev_output;
		p->output_ctx = s;
		s->devs[s->ndev++] = p;
	}
	s->last_t = -1e9;
	return s;
}

void ism433_free(ism433 *s)
{
	if (!s) return;
	for (unsigned i = 0; i < s->ndev; i++) { free(s->devs[i]->decode_ctx); free(s->devs[i]); }
	free(s->devs);
	pulse_detect_free(s->pd);
	free(s);
}

unsigned ism433_events(const ism433 *s) { return s->events; }
unsigned ism433_protocols(const ism433 *s) { return s->ndev; }
double ism433_since_last(const ism433 *s) { return (double)time(NULL) - s->last_t; }

/* ------------------------------------------------------------ flow (after rtl_433 r_flow.c) */

static int run_demods(ism433 *s, pulse_data_t *p, int fsk)
{
	int ev = 0;
	unsigned next = 0;
	for (unsigned prio = 0; !ev && prio < UINT_MAX; prio = next) {
		next = UINT_MAX;
		for (unsigned i = 0; i < s->ndev; i++) {
			r_device *d = s->devs[i];
			if (d->priority > prio && d->priority < next) next = d->priority;
			if (d->priority != prio) continue;
			unsigned m = d->modulation;
			if (!fsk) switch (m) {
			case OOK_PULSE_PCM: ev += pulse_slicer_pcm(p, d); break;
			case OOK_PULSE_PPM: ev += pulse_slicer_ppm(p, d); break;
			case OOK_PULSE_PWM: ev += pulse_slicer_pwm(p, d); break;
			case OOK_PULSE_MANCHESTER_ZEROBIT: ev += pulse_slicer_manchester_zerobit(p, d); break;
			case OOK_PULSE_PIWM_RAW: ev += pulse_slicer_piwm_raw(p, d); break;
			case OOK_PULSE_PIWM_DC: ev += pulse_slicer_piwm_dc(p, d); break;
			case OOK_PULSE_DMC: ev += pulse_slicer_dmc(p, d); break;
			case OOK_PULSE_PWM_OSV1: ev += pulse_slicer_osv1(p, d); break;
			case OOK_PULSE_NRZS: ev += pulse_slicer_nrzs(p, d); break;
			case OOK_PULSE_RZI: ev += pulse_slicer_rzi(p, d); break;
			default: break;
			} else switch (m) {
			case FSK_PULSE_PCM: ev += pulse_slicer_pcm(p, d); break;
			case FSK_PULSE_PWM: ev += pulse_slicer_pwm(p, d); break;
			case FSK_PULSE_MANCHESTER_ZEROBIT: ev += pulse_slicer_manchester_zerobit(p, d); break;
			default: break;
			}
		}
	}
	return ev;
}

static int detect_package(ism433 *s, unsigned n)
{
	for (;;) {
		pulse_detect_span_t span;
		int event = pulse_detect_package(s->pd, s->am, s->fm, (int)n, s->rate, s->pos, &s->pulses, &span);
		if (event == PULSE_DETECT_START || event == PULSE_DETECT_RESTART || event == PULSE_DETECT_RETRY)
			s->fsk_rejected = 0;
		unsigned ready = 0;
		for (unsigned d = 0; d < FSK_PULSE_DETECTOR_COUNT; d++)
			if (pulse_detect_fsk_package(&s->fsk[d], s->fm, &span, event, &s->pulses, &s->fsk_all[d], d))
				ready |= 1u << d;
		if (ready && !s->fsk_rejected) {
			for (unsigned d = 0; d < FSK_PULSE_DETECTOR_COUNT; d++)
				if (ready & (1u << d)) pulse_detect_fsk_finalize(&s->fsk[d], &s->pulses, &s->fsk_all[d], d);
			s->fsk_ready = ready;
			return PULSE_DATA_FSK;
		}
		if (event == PULSE_DETECT_OOK) return PULSE_DATA_OOK;
		if (event == PULSE_DETECT_END) return 0;
	}
}

static void process_block(ism433 *s)
{
	unsigned n = s->n;
	s->n = 0;
	if (!n) return;
	float avg_db = envelope_detect_nolut(s->iq, s->temp, n);

	/* auto level as in rtl_433 (-Y autolevel), so weak signals pass with a quiet dongle */
	if (s->min_level_auto == 0.0f) s->min_level_auto = s->min_level;
	if (s->noise_level == 0.0f) s->noise_level = s->min_level_auto - 3.0f;
	if (avg_db < s->noise_level + 3.0f) {
		s->noise_level = (s->noise_level * 7 + avg_db) / 8;
		if (s->noise_level < s->min_level - 3.0f && fabsf(s->min_level_auto - s->noise_level - 3.0f) > 1.0f) {
			s->min_level_auto = s->noise_level + 3.0f;
			pulse_detect_set_levels(s->pd, 0, 0.0f, s->min_level_auto, 9.0f, LOG_WARNING);
		}
	} else s->noise_level = (s->noise_level * 31 + avg_db) / 32;

	baseband_low_pass_filter(&s->lp, s->temp, s->am, n);
	baseband_demod_FM(&s->fmst, s->iq, s->fm, n, s->rate, 0.1f);

	for (unsigned d = 0; d < FSK_PULSE_DETECTOR_COUNT; d++) s->fsk_all[d].start_ago += n;
	s->fsk_pulses.start_ago += n;

	int type = PULSE_DATA_OOK;
	while (type) {
		type = detect_package(s, n);
		if (type == PULSE_DATA_OOK) {
			run_demods(s, &s->pulses, 0);
		} else if (type == PULSE_DATA_FSK) {
			int ev = 0;
			for (unsigned d = 0; d < FSK_PULSE_DETECTOR_COUNT && !ev; d++) {
				if (!(s->fsk_ready & (1u << d))) continue;
				s->fsk_pulses = s->fsk_all[d];
				ev += run_demods(s, &s->fsk_pulses, 1);
			}
			if (!ev && !(s->fsk_ready & (1u << FSK_PULSE_DETECTOR_CLASSIC))) {
				s->fsk_rejected = 1;
				pulse_detect_retry_fsk(s->pd);
				continue;
			}
			pulse_detect_skip_package(s->pd);
		}
	}
	s->pos += n;
}

void ism433_cu8(ism433 *s, const uint8_t *iq, unsigned n, ism433_emit emit, void *user)
{
	s->emit = emit; s->user = user;
	while (n) {
		unsigned k = BLK - s->n;
		if (k > n) k = n;
		memcpy(s->iq + 2 * s->n, iq, 2 * k);
		s->n += k; iq += 2 * k; n -= k;
		if (s->n == BLK) process_block(s);
	}
}

void ism433_sample(ism433 *s, float complex z, ism433_emit emit, void *user)
{
	s->emit = emit; s->user = user;
	/* the app's samples are the dongle's bytes scaled by 1/127.5 (then low-pass filtered), so
	 * scaling back gives rtl_433 the same levels a dongle feeds it; no AGC needed */
	float i = crealf(z) * 127.5f + 128.0f, q = cimagf(z) * 127.5f + 128.0f;   /* +0.5 rounds */
	s->iq[2 * s->n] = (uint8_t)(i < 0 ? 0 : i > 255 ? 255 : i);
	s->iq[2 * s->n + 1] = (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : q);
	if (++s->n == BLK) process_block(s);
}
