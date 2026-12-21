package lt.rtltv;

/** JNI bindings to the DVB-T engine (dvbcore + librtlsdr + libusb). */
final class Native {
    static { System.loadLibrary("rtltv"); }

    static native long open(int fd, int gainTenths, boolean bias);
    static native String lastError();
    static native void close(long ctx);
    static native boolean alive(long ctx);
    static native void setGain(long ctx, int gainTenths);
    static native void setBias(long ctx, boolean on);
    static native boolean tune(long ctx, int freq, int bw, int timeoutMs);
    /** energy of the channel above the receiver noise in dB (SDR mode, ~1 s pause of the stream); -1 on failure */
    static native double energy(long ctx, int freq, int bw);
    static native void restartAcquisition(long ctx);
    /** boost profile = double[18]: 14 receiver knobs, then CNR/PER before and after; null = normal settings */
    static native void setTuning(long ctx, double[] profile);
    interface Progress { void on(int percent); }
    /** blocking 1–4 min; returns 1 improved (out filled), 0 nothing better, -1 cancelled/no signal */
    static native int boost(long ctx, int freq, int bw, double[] out, Progress cb);
    static native void cancelBoost();
    static native int getPpm(long ctx);
    static native void setPpm(long ctx, int ppm);
    /** measure the crystal error on a strong multiplex and apply it; 1 = ok (out[0] = ppm); cancel with cancelBoost */
    static native int calibratePpm(long ctx, int freq, int bw, int[] out, Progress cb);
    static native int waitServices(long ctx, int ms);
    static native String signal(long ctx);
    /** channels of other multiplexes from the network tables (NIT + SDT other), JSON array */
    static native String network(long ctx);
    static native String services(long ctx);
    static native void startStream(long ctx, int sid, int writeFd);
    static native void stopStream(long ctx);
    static native boolean recordStart(long ctx, String path);
    static native void recordStop(long ctx);
    static native int epgVersion(long ctx);
    static native int epgSections(long ctx);
    static native String epg(long ctx);
    static native String report(int fd);
}
