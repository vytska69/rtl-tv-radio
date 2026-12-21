/* JNI bridge between the Android app (lt.rtltv.Native) and dvbcore. GPL-3.0-or-later */
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include "dvbcore.h"
#include "devreport.h"

static char g_err[64];
static int g_out_fd = -1;
static pthread_mutex_t g_out_lk = PTHREAD_MUTEX_INITIALIZER;

/* ---- tiny JSON builder ---- */
typedef struct { char *b; size_t n, cap; } js;
static void js_add(js *j, const char *s, size_t n)
{
	if (j->n + n + 1 > j->cap) {
		size_t nc = j->cap ? j->cap * 2 : 4096;
		while (nc < j->n + n + 1) nc *= 2;
		char *nb = realloc(j->b, nc);
		if (!nb) return;
		j->b = nb; j->cap = nc;
	}
	memcpy(j->b + j->n, s, n);
	j->n += n;
	j->b[j->n] = 0;
}
static void js_raw(js *j, const char *s) { js_add(j, s, strlen(s)); }
static void js_str(js *j, const char *s)
{
	js_add(j, "\"", 1);
	for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
		char e[8];
		if (*p == '"' || *p == '\\') { e[0] = '\\'; e[1] = (char)*p; js_add(j, e, 2); }
		else if (*p < 0x20) { snprintf(e, sizeof e, "\\u%04x", *p); js_add(j, e, 6); }
		else js_add(j, (const char *)p, 1);
	}
	js_add(j, "\"", 1);
}
static void js_num(js *j, const char *key, double v, int first)
{
	char b[96];
	snprintf(b, sizeof b, "%s\"%s\":%.3f", first ? "" : ",", key, v);
	js_raw(j, b);
}
static jstring js_finish(JNIEnv *env, js *j)
{
	jstring r = (*env)->NewStringUTF(env, j->b ? j->b : "");
	free(j->b);
	return r;
}

#define FN(name) Java_lt_rtltv_Native_##name
#define CTX(p) ((dvb_ctx *)(intptr_t)(p))

JNIEXPORT jlong JNICALL FN(open)(JNIEnv *env, jclass cls, jint fd, jint gain, jboolean bias)
{
	(void)env; (void)cls;
	g_err[0] = 0;
	dvb_ctx *c = dvb_open_fd(fd, gain, bias ? 1 : 0, g_err, sizeof g_err);
	return (jlong)(intptr_t)c;
}

JNIEXPORT jstring JNICALL FN(lastError)(JNIEnv *env, jclass cls) { (void)cls; return (*env)->NewStringUTF(env, g_err); }

JNIEXPORT void JNICALL FN(close)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; if (c) dvb_close(CTX(c)); }
JNIEXPORT jboolean JNICALL FN(alive)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; return c && dvb_is_alive(CTX(c)); }
JNIEXPORT void JNICALL FN(setGain)(JNIEnv *env, jclass cls, jlong c, jint g) { (void)env; (void)cls; dvb_set_gain(CTX(c), g); }
JNIEXPORT void JNICALL FN(setBias)(JNIEnv *env, jclass cls, jlong c, jboolean on) { (void)env; (void)cls; dvb_set_bias_tee(CTX(c), on ? 1 : 0); }
JNIEXPORT jdouble JNICALL FN(energy)(JNIEnv *env, jclass cls, jlong c, jint f, jint bw)
{
	(void)env; (void)cls;
	double e = 0;
	return dvb_channel_energy(CTX(c), (uint32_t)f, (uint32_t)bw, &e) == 0 ? e : -1;
}
JNIEXPORT jboolean JNICALL FN(tune)(JNIEnv *env, jclass cls, jlong c, jint f, jint bw, jint t) { (void)env; (void)cls; return dvb_tune(CTX(c), (uint32_t)f, (uint32_t)bw, t) == 1; }
/* ---- signal boost: profile = double[18] (14 knobs as in dvb_tuning, then cnr/per before, cnr/per after) ---- */
/* profile array: DVB_TUNING_NKNOBS knobs, then cnr/per before, cnr/per after (old profiles: 14 knobs) */
static void arr_to_tuning(JNIEnv *env, jdoubleArray a, dvb_tuning *t)
{
	memset(t, 0, sizeof *t);
	t->inc = 1; t->cci = 1; t->aci = 1; t->lg3 = 0x18;
	int n = (*env)->GetArrayLength(env, a);
	int nk = n >= DVB_TUNING_NKNOBS + 4 ? DVB_TUNING_NKNOBS : 14;
	jdouble v[DVB_TUNING_NKNOBS + 4];
	if (n < nk + 4) return;
	(*env)->GetDoubleArrayRegion(env, a, 0, nk + 4, v);
	int *p = &t->lna;
	for (int i = 0; i < nk; i++) p[i] = (int)v[i];
	t->cnr_before = v[nk]; t->per_before = v[nk + 1]; t->cnr_after = v[nk + 2]; t->per_after = v[nk + 3];
	t->valid = 1;
}
static void tuning_to_arr(JNIEnv *env, const dvb_tuning *t, jdoubleArray a)
{
	jdouble v[DVB_TUNING_NKNOBS + 4];
	const int *p = &t->lna;
	for (int i = 0; i < DVB_TUNING_NKNOBS; i++) v[i] = p[i];
	v[DVB_TUNING_NKNOBS] = t->cnr_before; v[DVB_TUNING_NKNOBS + 1] = t->per_before;
	v[DVB_TUNING_NKNOBS + 2] = t->cnr_after; v[DVB_TUNING_NKNOBS + 3] = t->per_after;
	(*env)->SetDoubleArrayRegion(env, a, 0, DVB_TUNING_NKNOBS + 4, v);
}
JNIEXPORT void JNICALL FN(setTuning)(JNIEnv *env, jclass cls, jlong c, jdoubleArray a)
{
	(void)cls;
	if (!a) { dvb_set_tuning(CTX(c), NULL); return; }
	dvb_tuning t; arr_to_tuning(env, a, &t); dvb_set_tuning(CTX(c), &t);
}
static volatile int g_boost_cancel;
typedef struct { JNIEnv *env; jobject cb; jmethodID m; } bcb_t;
static void boost_cb(void *user, int pct)
{
	bcb_t *b = user;
	if (b->cb) (*b->env)->CallVoidMethod(b->env, b->cb, b->m, pct);
}
JNIEXPORT jint JNICALL FN(boost)(JNIEnv *env, jclass cls, jlong c, jint f, jint bw, jdoubleArray out, jobject cb)
{
	(void)cls;
	g_boost_cancel = 0;
	bcb_t b = {env, cb, NULL};
	if (cb) b.m = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "on", "(I)V");
	dvb_tuning t;
	memset(&t, 0, sizeof t);
	int r = dvb_boost(CTX(c), (uint32_t)f, (uint32_t)bw, &t, &g_boost_cancel, boost_cb, &b);
	if (out) tuning_to_arr(env, &t, out);
	return r;
}
JNIEXPORT void JNICALL FN(cancelBoost)(JNIEnv *env, jclass cls) { (void)env; (void)cls; g_boost_cancel = 1; }

/* ---- frequency (crystal) correction ---- */
JNIEXPORT jint JNICALL FN(getPpm)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; return dvb_get_ppm(CTX(c)); }
JNIEXPORT void JNICALL FN(setPpm)(JNIEnv *env, jclass cls, jlong c, jint ppm) { (void)env; (void)cls; dvb_set_ppm(CTX(c), ppm); }
/* returns 1 ok (out[0] = ppm), -1 no lock / cancelled (cancel with cancelBoost) */
JNIEXPORT jint JNICALL FN(calibratePpm)(JNIEnv *env, jclass cls, jlong c, jint f, jint bw, jintArray out, jobject cb)
{
	(void)cls;
	g_boost_cancel = 0;
	bcb_t b = {env, cb, NULL};
	if (cb) b.m = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cb), "on", "(I)V");
	int ppm = 0;
	int r = dvb_calibrate_ppm(CTX(c), (uint32_t)f, (uint32_t)bw, &ppm, &g_boost_cancel, boost_cb, &b);
	if (out) { jint v = ppm; (*env)->SetIntArrayRegion(env, out, 0, 1, &v); }
	return r;
}

JNIEXPORT void JNICALL FN(restartAcquisition)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; dvb_restart_acquisition(CTX(c)); }
JNIEXPORT jint JNICALL FN(waitServices)(JNIEnv *env, jclass cls, jlong c, jint ms) { (void)env; (void)cls; return dvb_wait_services(CTX(c), ms); }

/* network directory (NIT + SDT other) as a JSON array */
JNIEXPORT jstring JNICALL FN(network)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	static dvb_netsvc arr[512];
	int n = dvb_get_network(CTX(c), arr, 512);
	js j = {0};
	js_raw(&j, "[");
	for (int i = 0; i < n; i++) {
		js_raw(&j, i ? ",{" : "{");
		js_num(&j, "freq", arr[i].freq, 1);
		js_num(&j, "bw", arr[i].bw, 0);
		js_num(&j, "sid", arr[i].sid, 0);
		js_num(&j, "onid", arr[i].onid, 0);
		js_num(&j, "tsid", arr[i].tsid, 0);
		js_num(&j, "lcn", arr[i].lcn, 0);
		js_num(&j, "type", arr[i].type, 0);
		js_num(&j, "scrambled", arr[i].scrambled, 0);
		js_raw(&j, ",\"name\":"); js_str(&j, arr[i].name);
		js_raw(&j, ",\"provider\":"); js_str(&j, arr[i].provider);
		js_raw(&j, "}");
	}
	js_raw(&j, "]");
	return js_finish(env, &j);
}

JNIEXPORT jstring JNICALL FN(signal)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	dvb_signal s;
	dvb_get_signal(CTX(c), &s);
	js j = {0};
	js_raw(&j, "{");
	js_num(&j, "locked", s.locked, 1);
	js_num(&j, "has", s.has_signal, 0);
	js_num(&j, "strength", s.strength, 0);
	js_num(&j, "cnr", s.cnr, 0);
	js_num(&j, "per", s.per, 0);
	js_num(&j, "packets", (double)s.packets, 0);
	js_raw(&j, ",\"mod\":"); js_str(&j, s.modulation);
	js_raw(&j, ",\"cr\":"); js_str(&j, s.code_rate);
	js_raw(&j, ",\"gi\":"); js_str(&j, s.guard);
	js_raw(&j, ",\"fft\":"); js_str(&j, s.fft);
	js_raw(&j, "}");
	return js_finish(env, &j);
}

JNIEXPORT jstring JNICALL FN(services)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	dvb_service sv[128];
	int n = dvb_get_services(CTX(c), sv, 128);
	js j = {0};
	js_raw(&j, "[");
	for (int i = 0; i < n; i++) {
		if (i) js_raw(&j, ",");
		js_raw(&j, "{");
		js_num(&j, "sid", sv[i].sid, 1);
		js_num(&j, "onid", sv[i].onid, 0);
		js_num(&j, "tsid", sv[i].tsid, 0);
		js_num(&j, "lcn", sv[i].lcn, 0);
		js_num(&j, "type", sv[i].type, 0);
		js_num(&j, "scr", sv[i].scrambled, 0);
		js_num(&j, "v", sv[i].has_video, 0);
		js_num(&j, "a", sv[i].has_audio, 0);
		js_raw(&j, ",\"name\":"); js_str(&j, sv[i].name);
		js_raw(&j, ",\"prov\":"); js_str(&j, sv[i].provider);
		js_raw(&j, "}");
	}
	js_raw(&j, "]");
	return js_finish(env, &j);
}

static void ts_out(const uint8_t *d, size_t n, void *user)
{
	(void)user;
	pthread_mutex_lock(&g_out_lk);
	int fd = g_out_fd;
	size_t o = 0;
	while (fd >= 0 && o < n) {
		ssize_t w = write(fd, d + o, n - o);
		if (w < 0) {
			if (errno == EINTR) continue;
			close(fd);
			g_out_fd = fd = -1;
			break;
		}
		o += (size_t)w;
	}
	pthread_mutex_unlock(&g_out_lk);
}

/* stream one programme (single-program TS) into a pipe write end owned by native code from now on */
JNIEXPORT void JNICALL FN(startStream)(JNIEnv *env, jclass cls, jlong c, jint sid, jint fd)
{
	(void)env; (void)cls;
	dvb_select_service(CTX(c), -1, NULL, NULL);
	pthread_mutex_lock(&g_out_lk);
	if (g_out_fd >= 0) close(g_out_fd);
	g_out_fd = fd;
	pthread_mutex_unlock(&g_out_lk);
	dvb_select_service(CTX(c), sid, ts_out, NULL);
}

JNIEXPORT void JNICALL FN(stopStream)(JNIEnv *env, jclass cls, jlong c)
{
	(void)env; (void)cls;
	if (c) dvb_select_service(CTX(c), -1, NULL, NULL);
	pthread_mutex_lock(&g_out_lk);
	if (g_out_fd >= 0) close(g_out_fd);
	g_out_fd = -1;
	pthread_mutex_unlock(&g_out_lk);
}

JNIEXPORT jboolean JNICALL FN(recordStart)(JNIEnv *env, jclass cls, jlong c, jstring path)
{
	(void)cls;
	const char *p = (*env)->GetStringUTFChars(env, path, NULL);
	int r = dvb_record_start(CTX(c), p);
	(*env)->ReleaseStringUTFChars(env, path, p);
	return r == 0;
}

JNIEXPORT void JNICALL FN(recordStop)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; dvb_record_stop(CTX(c)); }
JNIEXPORT jint JNICALL FN(epgVersion)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; return (jint)dvb_epg_version(CTX(c)); }
JNIEXPORT jint JNICALL FN(epgSections)(JNIEnv *env, jclass cls, jlong c) { (void)env; (void)cls; return (jint)dvb_epg_sections(CTX(c)); }

JNIEXPORT jstring JNICALL FN(epg)(JNIEnv *env, jclass cls, jlong c)
{
	(void)cls;
	dvb_event *ev = NULL;
	int n = dvb_epg_snapshot(CTX(c), &ev);
	js j = {0};
	js_raw(&j, "[");
	for (int i = 0; i < n; i++) {
		char key[48];
		snprintf(key, sizeof key, "%u-%u-%u", ev[i].onid, ev[i].tsid, ev[i].sid);
		if (i) js_raw(&j, ",");
		js_raw(&j, "{\"k\":"); js_str(&j, key);
		js_num(&j, "id", ev[i].event_id, 0);
		js_num(&j, "s", (double)ev[i].start, 0);
		js_num(&j, "d", ev[i].duration, 0);
		js_num(&j, "c", ev[i].content, 0);
		js_num(&j, "r", ev[i].rating, 0);
		js_raw(&j, ",\"t\":"); js_str(&j, ev[i].title);
		js_raw(&j, ",\"x\":"); js_str(&j, ev[i].text);
		js_raw(&j, "}");
	}
	js_raw(&j, "]");
	dvb_epg_free(ev, n);
	return js_finish(env, &j);
}

JNIEXPORT jstring JNICALL FN(report)(JNIEnv *env, jclass cls, jint fd)
{
	(void)cls;
	size_t cap = 128 * 1024;
	char *b = calloc(1, cap);
	if (!b) return (*env)->NewStringUTF(env, "");
	dvb_device_report_fd(fd, b, cap);
	jstring r = (*env)->NewStringUTF(env, b);
	free(b);
	return r;
}
