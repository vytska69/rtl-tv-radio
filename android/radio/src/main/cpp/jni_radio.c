/* JNI bridge for RTL Radio (Android) – wraps radio/Core/sdrcore. GPL-3.0-or-later */
#include <jni.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "sdrcore.h"

#define FN(name) Java_lt_rtlradio_Native_##name
#define CTX(h) ((sdr_ctx *)(intptr_t)(h))

static char g_err[64];
static volatile int g_cancel;

JNIEXPORT jlong JNICALL FN(open)(JNIEnv *env, jclass cls, jint fd)
{
	(void)env; (void)cls;
	g_err[0] = 0;
	return (jlong)(intptr_t)sdr_open_fd(fd, g_err, sizeof g_err);
}
JNIEXPORT jstring JNICALL FN(lastError)(JNIEnv *env, jclass cls) { (void)cls; return (*env)->NewStringUTF(env, g_err); }
JNIEXPORT void JNICALL FN(close)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; if (c) sdr_close(CTX(c)); }
JNIEXPORT jboolean JNICALL FN(alive)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; return c && sdr_alive(CTX(c)); }
JNIEXPORT void JNICALL FN(setGain)(JNIEnv *env, jclass cls, jlong c, jint g) { (void)env; (void)cls; sdr_set_gain(CTX(c), g); }
JNIEXPORT void JNICALL FN(setBias)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_bias_tee(CTX(c), on); }
JNIEXPORT void JNICALL FN(setPpm)(JNIEnv *env, jclass cls, jlong c, jint p) { (void)env; (void)cls; sdr_set_ppm(CTX(c), p); }
JNIEXPORT void JNICALL FN(tune)(JNIEnv *env, jclass cls, jlong c, jint f) { (void)env; (void)cls; sdr_tune(CTX(c), (uint32_t)f); }
/* Decoders offered on Android: broadcast, aircraft/ship/amateur telemetry, sensors, sondes, weather
   pictures. Modes that would surface other people's private communications are not offered. */
static int mode_allowed(int m)
{
	return m < SDR_ADSB || m == SDR_ADSB || m == SDR_AIS || m == SDR_APRS || m == SDR_ISM || m == SDR_LRPT
		|| m == SDR_SONDE || m == SDR_DAB;
}
JNIEXPORT void JNICALL FN(setMode)(JNIEnv *env, jclass cls, jlong c, jint m, jint bw)
{
	(void)env; (void)cls;
	if (!mode_allowed(m)) { m = SDR_WFM; bw = 0; }
	sdr_set_mode(CTX(c), m, bw);
}
JNIEXPORT jint JNICALL FN(modeHomeFreq)(JNIEnv *env, jclass cls, jint m) { (void)env; (void)cls; return (jint)sdr_mode_home_freq(m); }
JNIEXPORT void JNICALL FN(setVolume)(JNIEnv *env, jclass cls, jlong c, jfloat v) { (void)env; (void)cls; sdr_set_volume(CTX(c), v); }
JNIEXPORT void JNICALL FN(setMuted)(JNIEnv *env, jclass cls, jlong c, jboolean m) { (void)env; (void)cls; sdr_set_muted(CTX(c), m); }
JNIEXPORT void JNICALL FN(setSquelch)(JNIEnv *env, jclass cls, jlong c, jdouble s) { (void)env; (void)cls; sdr_set_squelch(CTX(c), s); }
JNIEXPORT void JNICALL FN(setStereo)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_stereo(CTX(c), on); }
JNIEXPORT void JNICALL FN(setDeemphasis)(JNIEnv *env, jclass cls, jlong c, jint us) { (void)env; (void)cls; sdr_set_deemphasis(CTX(c), us); }
JNIEXPORT void JNICALL FN(resetRds)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; sdr_reset_rds(CTX(c)); }
JNIEXPORT void JNICALL FN(setNoiseReduction)(JNIEnv *env, jclass cls, jlong c, jint l) { (void)env; (void)cls; sdr_set_noise_reduction(CTX(c), l); }
JNIEXPORT void JNICALL FN(setNoiseBlanker)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_noise_blanker(CTX(c), on); }
JNIEXPORT void JNICALL FN(setSyncAm)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_sync_am(CTX(c), on); }
JNIEXPORT void JNICALL FN(setAdaptiveFm)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_adaptive_fm(CTX(c), on); }
JNIEXPORT void JNICALL FN(setFmEq)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_fm_eq(CTX(c), on); }
JNIEXPORT void JNICALL FN(setFmIms)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_fm_ims(CTX(c), on); }
JNIEXPORT void JNICALL FN(setSoftmute)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; sdr_set_softmute(CTX(c), on); }
JNIEXPORT jint JNICALL FN(fmBandwidth)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; return sdr_fm_bandwidth(CTX(c)); }
JNIEXPORT void JNICALL FN(cancel)(JNIEnv *env, jclass cls) { (void)env; (void)cls; g_cancel = 1; }
JNIEXPORT jint JNICALL FN(optimizeGain)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; g_cancel = 0; return sdr_optimize_gain(CTX(c), &g_cancel); }

/* {level dB, snr dB, noise dB, stereo, squelch open, overload, freq, mode, multipath %, usn %, offset kHz, fm bw} */
JNIEXPORT jdoubleArray JNICALL FN(status)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	sdr_status s;
	memset(&s, 0, sizeof s);
	sdr_get_status(CTX(c), &s);
	jdouble v[12] = {s.level_db, s.snr_db, s.noise_db, s.stereo, s.squelch_open, s.overload, (double)s.freq, s.mode,
		s.multipath, s.usn, s.offset_khz, s.fm_bw};
	jdoubleArray a = (*env)->NewDoubleArray(env, 12);
	(*env)->SetDoubleArrayRegion(env, a, 0, 12, v);
	return a;
}

static void json_str(char *o, size_t n, const char *s)
{
	size_t k = 0;
	if (k < n - 1) o[k++] = '"';
	for (; *s && k < n - 8; s++) {
		unsigned char ch = (unsigned char)*s;
		if (ch == '"' || ch == '\\') { o[k++] = '\\'; o[k++] = (char)ch; }
		else if (ch < 0x20) { k += (size_t)snprintf(o + k, n - k, "\\u%04x", ch); }
		else o[k++] = (char)ch;
	}
	o[k++] = '"';
	o[k] = 0;
}

JNIEXPORT jstring JNICALL FN(rds)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	sdr_rds r;
	memset(&r, 0, sizeof r);
	sdr_get_rds(CTX(c), &r);
	char ps[160], pp[160], rt[1200], out[2000];
	json_str(ps, sizeof ps, r.ps);
	json_str(pp, sizeof pp, r.ps_partial);
	json_str(rt, sizeof rt, r.rt);
	char ct[64] = "\"\"";
	if (r.has_ct) {
		int off = r.ct_offset_half_hours * 30, h = r.ct_hour * 60 + r.ct_min + off;
		h = ((h % 1440) + 1440) % 1440;
		snprintf(ct, sizeof ct, "\"%02d:%02d\"", h / 60, h % 60);
	}
	snprintf(out, sizeof out, "{\"synced\":%d,\"groups\":%u,\"haspi\":%d,\"pi\":%u,\"pty\":%d,\"tp\":%d,\"ta\":%d,\"ps\":%s,\"psp\":%s,\"rt\":%s,\"ct\":%s}",
		r.synced, r.groups, r.has_pi, r.pi, r.pty, r.tp, r.ta, ps, pp, rt, ct);
	return (*env)->NewStringUTF(env, out);
}

typedef struct { JNIEnv *env; jobject cb; jmethodID m; } pcb_t;
static void sweep_cb(double frac, void *user)
{
	pcb_t *p = user;
	if (p->cb) (*p->env)->CallVoidMethod(p->env, p->cb, p->m, (jint)(frac * 100));
}

/* blocking wideband sweep: returns dBFS bins; geom[0] = first bin Hz, geom[1] = bin width Hz */
JNIEXPORT jfloatArray JNICALL FN(sweep)(JNIEnv *env, jclass cls, jlong c, jdouble start, jdouble stop, jdouble res, jdoubleArray geom, jobject cb)
{
	(void)cls;
	g_cancel = 0;
	pcb_t p = {env, cb, NULL};
	if (cb) p.m = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "on", "(I)V");
	float *out = NULL;
	double first = 0, bin = 0;
	int n = sdr_sweep(CTX(c), start, stop, res, &out, &first, &bin, &g_cancel, sweep_cb, &p);
	jdouble g[2] = {first, bin};
	(*env)->SetDoubleArrayRegion(env, geom, 0, 2, g);
	jfloatArray a = (*env)->NewFloatArray(env, n > 0 ? n : 0);
	if (n > 0) (*env)->SetFloatArrayRegion(env, a, 0, n, out);
	if (out) sdr_free(out);
	return a;
}

JNIEXPORT jboolean JNICALL FN(cancelled)(JNIEnv *env, jclass cls) { (void)env; (void)cls; return g_cancel != 0; }


/* ---- decoded items: JSON array [{k,id,f,ti,tx,la,lo,v1,v2,v3,t}] ---- */
JNIEXPORT jstring JNICALL FN(pollItems)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	static sdr_item it[128];
	int n = sdr_poll_items(CTX(c), it, 128);
	size_t cap = 1024 + (size_t)n * 640, k = 0;
	char *out = malloc(cap);
	if (!out) return (*env)->NewStringUTF(env, "[]");
	out[k++] = '[';
	int first = 1;
	for (int i = 0; i < n; i++) {
		if (it[i].kind == SDR_IT_PAGER || it[i].kind == SDR_IT_CELL) continue;
		char ti[200], tx[1000];
		json_str(ti, sizeof ti, it[i].title);
		json_str(tx, sizeof tx, it[i].text);
		k += (size_t)snprintf(out + k, cap - k, "%s{\"k\":%d,\"id\":%u,\"f\":%d,\"ti\":%s,\"tx\":%s,\"la\":%.6f,\"lo\":%.6f,\"v1\":%.3f,\"v2\":%.3f,\"v3\":%.3f,\"t\":%.0f}",
			first ? "" : ",", it[i].kind, it[i].id, it[i].flags, ti, tx, it[i].lat, it[i].lon, it[i].v1, it[i].v2, it[i].v3, it[i].t);
		first = 0;
	}
	out[k++] = ']'; out[k] = 0;
	jstring r = (*env)->NewStringUTF(env, out);
	free(out);
	return r;
}

/* ---- DAB ---- */
JNIEXPORT jint JNICALL FN(dabChannelCount)(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dab_channel_count(); }
JNIEXPORT jint JNICALL FN(dabChannelFreq)(JNIEnv *env, jclass cls, jint i) { (void)env; (void)cls; return (jint)dab_channel_freq(i); }
JNIEXPORT jstring JNICALL FN(dabChannelName)(JNIEnv *env, jclass cls, jint i) { (void)cls; return (*env)->NewStringUTF(env, dab_channel_name(i)); }
JNIEXPORT void JNICALL FN(dabSelect)(JNIEnv *env, jclass cls, jlong c, jint sid) { (void)env; (void)cls; sdr_dab_select(CTX(c), (uint32_t)sid); }
/* {"on":0} when DAB is not running */
JNIEXPORT jstring JNICALL FN(dabStatus)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	dab_status st;
	memset(&st, 0, sizeof st);
	if (!sdr_dab_status(CTX(c), &st)) return (*env)->NewStringUTF(env, "{\"on\":0}");
	static dab_service sv[DAB_MAX_SERVICES];
	int n = sdr_dab_services(CTX(c), sv, DAB_MAX_SERVICES);
	size_t cap = 4096 + (size_t)n * 256, k = 0;
	char *out = malloc(cap);
	if (!out) return (*env)->NewStringUTF(env, "{\"on\":0}");
	char en[200], dls[900], au[200];
	json_str(en, sizeof en, st.ensemble);
	json_str(dls, sizeof dls, st.dls);
	json_str(au, sizeof au, st.audio_desc);
	int q = st.au_total > 0 ? (int)(100.0 * st.au_ok / st.au_total + 0.5) : 0;
	k += (size_t)snprintf(out + k, cap - k, "{\"on\":1,\"sync\":%d,\"ens\":%s,\"sel\":%u,\"dls\":%s,\"au\":%s,\"q\":%d,\"snr\":%.0f,\"sv\":[",
		st.sync, en, st.sel_sid, dls, au, q, st.snr_db);
	for (int i = 0; i < n; i++) {
		char lb[200];
		json_str(lb, sizeof lb, sv[i].label);
		k += (size_t)snprintf(out + k, cap - k, "%s{\"sid\":%u,\"l\":%s,\"br\":%d,\"p\":%d}", i ? "," : "", sv[i].sid, lb, sv[i].bitrate, sv[i].dabplus);
	}
	snprintf(out + k, cap - k, "]}");
	jstring r = (*env)->NewStringUTF(env, out);
	free(out);
	return r;
}

/* ---- weather satellite picture: {width, apid, rows} and 8-bit grey rows ---- */
JNIEXPORT jintArray JNICALL FN(imageInfo)(JNIEnv *env, jclass cls, jlong c, jint ch)
{
	(void)cls;
	int apid = 0, rows = 0;
	int w = sdr_image_info(CTX(c), ch, &apid, &rows);
	jint v[3] = {w, apid, rows};
	jintArray a = (*env)->NewIntArray(env, 3);
	(*env)->SetIntArrayRegion(env, a, 0, 3, v);
	return a;
}
JNIEXPORT jbyteArray JNICALL FN(imageCopy)(JNIEnv *env, jclass cls, jlong c, jint ch, jint width, jint rows)
{
	(void)cls;
	if (width <= 0 || rows <= 0) return (*env)->NewByteArray(env, 0);
	uint8_t *buf = malloc((size_t)width * (size_t)rows);
	if (!buf) return (*env)->NewByteArray(env, 0);
	int got = sdr_image_copy(CTX(c), ch, buf, rows);
	jbyteArray a = (*env)->NewByteArray(env, got * width);
	(*env)->SetByteArrayRegion(env, a, 0, got * width, (const jbyte *)buf);
	free(buf);
	return a;
}

/* ---- WAV recording (broadcast listening only; the app decides when it is offered) ---- */
JNIEXPORT jboolean JNICALL FN(recordStart)(JNIEnv *env, jclass cls, jlong c, jstring path)
{
	(void)cls;
	const char *p = (*env)->GetStringUTFChars(env, path, NULL);
	int r = sdr_record_start(CTX(c), p);
	(*env)->ReleaseStringUTFChars(env, path, p);
	return r == 0;
}
JNIEXPORT void JNICALL FN(recordStop)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; sdr_record_stop(CTX(c)); }
