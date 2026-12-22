package lt.rtlradio;

/** JNI bridge to radio/Core/sdrcore (WFM stereo + RDS, NFM, AM, SSB, CW, sweeps). */
final class Native {
    static { System.loadLibrary("rtlradio"); }
    interface Progress { void on(int percent); }

    static final int WFM = 0, NFM = 1, AM = 2, USB = 3, LSB = 4, CW = 5;
    /** decoders offered on Android (same numbers as sdrcore) */
    static final int ADSB = 6, AIS = 7, APRS = 10, ISM = 11, LRPT = 13, SONDE = 15, DAB = 17;
    static native int modeHomeFreq(int mode);
    /** JSON array of decoded items {k,id,f,ti,tx,la,lo,v1,v2,v3,t} */
    static native String pollItems(long c);
    static native int dabChannelCount();
    static native int dabChannelFreq(int i);
    static native String dabChannelName(int i);
    static native void dabSelect(long c, int sid);
    /** {"on":0} or {"on":1,sync,ens,sel,dls,au,q,snr,sv:[{sid,l,br,p}]} */
    static native String dabStatus(long c);
    /** {width, apid, rows} of satellite picture channel 0..2 */
    static native int[] imageInfo(long c, int ch);
    static native byte[] imageCopy(long c, int ch, int width, int rows);
    static native boolean recordStart(long c, String wavPath);
    static native void recordStop(long c);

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
