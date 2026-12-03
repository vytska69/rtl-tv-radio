package lt.rtltv;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;

/**
 * Antenna aiming tone: short beeps whose pitch follows the signal quality (CNR), so the antenna can be
 * moved and the best spot found by ear, much faster than with speech.
 *   no signal: a low tick every second; weak: pitch 220 Hz at 8 dB rising to 880 Hz at 24 dB;
 *   locked without errors: a double beep (watchable).
 */
final class AimTone {
    private static final int SR = 24000;
    private volatile boolean on;
    private Thread th;

    boolean running() { return on; }

    void start() {
        if (on) return;
        on = true;
        th = new Thread(this::run, "aimtone");
        th.start();
    }

    void stop() { on = false; }

    private void run() {
        int min = AudioTrack.getMinBufferSize(SR, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT);
        AudioTrack t = new AudioTrack.Builder()
            .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ASSISTANCE_SONIFICATION)
                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build())
            .setAudioFormat(new AudioFormat.Builder().setSampleRate(SR).setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build())
            .setBufferSizeInBytes(Math.max(min, SR / 2)).setTransferMode(AudioTrack.MODE_STREAM).build();
        t.play();
        double phase = 0;
        while (on) {
            SignalInfo s = Engine.get().signal;
            short[] buf;
            if (!s.has) {
                buf = beep(110, 0.04, 0.96, 0.25, phase);              // tick once a second
            } else {
                double cnr = Math.max(4, Math.min(28, s.cnr));
                double f = 220 * Math.pow(2, (cnr - 8) / 8.0);          // 8 dB = 220 Hz, 16 dB = 440, 24 dB = 880
                boolean good = s.locked && s.errorPercent() == 0;
                if (good) {
                    short[] a = beep(f, 0.07, 0.05, 0.5, phase), b = beep(f * 1.5, 0.07, 0.11, 0.5, phase);
                    buf = new short[a.length + b.length];
                    System.arraycopy(a, 0, buf, 0, a.length);
                    System.arraycopy(b, 0, buf, a.length, b.length);
                } else {
                    buf = beep(f, 0.09, 0.16, s.locked ? 0.45 : 0.3, phase);
                }
            }
            t.write(buf, 0, buf.length);
        }
        t.stop();
        t.release();
    }

    /** tone of `len` seconds followed by `gap` seconds of silence, with soft edges */
    private static short[] beep(double f, double len, double gap, double vol, double phase) {
        int n = (int) (SR * len), m = (int) (SR * gap);
        short[] out = new short[n + m];
        int ramp = Math.max(1, SR / 400);
        for (int i = 0; i < n; i++) {
            double env = Math.min(1, Math.min(i, n - 1 - i) / (double) ramp);
            out[i] = (short) (Math.sin(phase + 2 * Math.PI * f * i / SR) * env * vol * 32767);
        }
        return out;
    }
}
