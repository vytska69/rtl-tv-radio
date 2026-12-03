package lt.rtlradio;

/** JNI bridge to radio/Core/sdrcore (WFM stereo + RDS, NFM, AM, SSB, CW, sweeps). */
final class Native {
    static { System.loadLibrary("rtlradio"); }
    interface Progress { void on(int percent); }

    static final int WFM = 0, NFM = 1, AM = 2, USB = 3, LSB = 4, CW = 5;

    static native long open(int fd);
    static native String lastError();
    static native void close(long c);
    static native boolean alive(long c);
    static native void setGain(long c, int tenths);   // < 0 automatic
    static native void setBias(long c, boolean on);
    static native void setPpm(long c, int ppm);
    static native void tune(long c, int hz);
    static native void setMode(long c, int mode, int bw);
    static native void setVolume(long c, float v);
    static native void setMuted(long c, boolean m);
    static native void setSquelch(long c, double snrDb);
    static native void setStereo(long c, boolean on);
    static native void setDeemphasis(long c, int us);
    static native void resetRds(long c);
    static native void setNoiseReduction(long c, int level);
    static native void setNoiseBlanker(long c, boolean on);
    static native void setSyncAm(long c, boolean on);
    static native void setAdaptiveFm(long c, boolean on);
    static native int fmBandwidth(long c);
    static native void setFmEq(long c, boolean on);
    static native void setFmIms(long c, boolean on);
    static native void setSoftmute(long c, boolean on);
    static native void cancel();
    static native boolean cancelled();
    static native int optimizeGain(long c);
    /** {level dB, snr dB, noise dB, stereo, squelch open, overload, freq, mode, multipath %, USN %, offset kHz, FM bandwidth} */
    static native double[] status(long c);
    static native String rds(long c);
    /** blocking; geom[0] = first bin Hz, geom[1] = bin width Hz */
    static native float[] sweep(long c, double start, double stop, double res, double[] geom, Progress p);
}
