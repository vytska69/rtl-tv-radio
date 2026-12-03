/* JNI bridge for RTL Radio (Android) – wraps radio/Core/sdrcore. GPL-2.0-or-later */
#include <jni.h>
#include <string.h>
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
JNIEXPORT void JNICALL FN(setMode)(JNIEnv *env, jclass cls, jlong c, jint m, jint bw) { (void)env; (void)cls; sdr_set_mode(CTX(c), m, bw); }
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
