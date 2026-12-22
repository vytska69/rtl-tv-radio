package lt.rtlradio;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Radio engine: USB device, tuning, RDS, seek and scans. Native calls run on one worker thread. */
final class Radio {
    enum DeviceState { NONE, PERMISSION, CONNECTING, READY, BUSY, LOST }
    interface Listener { void onRadioChanged(); }
    interface Announcer { void announce(String text); }

    static final class Station {
        long freq; int mode; String name = ""; double level; boolean memory; boolean info;   // info: a mobile carrier, nothing to listen to
        String title() { return name.isEmpty() ? Band.format(freq) : Band.format(freq) + " – " + name; }
        JSONObject json() throws Exception { return new JSONObject().put("f", freq).put("m", mode).put("n", name).put("l", level).put("x", info); }
        static Station of(JSONObject o, boolean mem) {
            Station s = new Station(); s.freq = o.optLong("f"); s.mode = o.optInt("m"); s.name = o.optString("n"); s.level = o.optDouble("l"); s.memory = mem;
            s.info = o.optBoolean("x"); return s;
        }
    }

    private static final String ACTION_PERMISSION = "lt.rtlradio.USB_PERMISSION";
    private static Radio inst;
    static Radio get() { return inst; }
    static void init(Context c) { if (inst == null) inst = new Radio(c.getApplicationContext()); }

    private final Context ctx;
    private final SharedPreferences prefs;
    final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final List<Listener> listeners = new ArrayList<>();
    Announcer announcer;

    volatile long h;
    private UsbDeviceConnection conn;
    private UsbDevice usbDevice;
    DeviceState deviceState = DeviceState.NONE;
    String deviceError = "";

    long freq;
    int mode, bw, step;
    boolean muted;
    // live
    double level = -120, snr;
    boolean stereo, overload;
    String ps = "", rt = "", ptyName = "", clock = "";
    boolean rdsSynced;
    private String lastAnnouncedPs = "";
    // long tasks
    volatile boolean busy;
    String busyText = "";
    int progress;
    final List<Station> stations = new ArrayList<>();
    final List<Station> memories = new ArrayList<>();

    private Radio(Context c) {
        ctx = c;
        prefs = c.getSharedPreferences("rtlradio", Context.MODE_PRIVATE);
        freq = prefs.getLong("freq", 100_000_000L);
        mode = prefs.getInt("mode", Native.WFM);
        bw = prefs.getInt("bw", Band.DEFAULT_BW[mode]);
        boolean okBw = false;
        for (int b : Band.BANDWIDTHS[mode]) if (b == bw) okBw = true;
        if (!okBw) bw = Band.DEFAULT_BW[mode];
        step = prefs.getInt("step", Band.stepFor(freq, mode));
        load("memories.json", memories, true);
        load("stations.json", stations, false);
        loadDabFound();
        ui.postDelayed(this::poll, 500);
    }

    // ---------------- listeners / speech ----------------
    void addListener(Listener l) { if (!listeners.contains(l)) listeners.add(l); }
    void removeListener(Listener l) { listeners.remove(l); }
    void changed() { for (Listener l : new ArrayList<>(listeners)) l.onRadioChanged(); }
    void say(String t) { if (announcer != null) announcer.announce(t); }
    String str(int id, Object... a) { return ctx.getString(id, a); }

    // ---------------- settings ----------------
    SharedPreferences prefs() { return prefs; }
    boolean gainAuto() { return prefs.getBoolean("gainAuto", true); }
    float gainDb() { return prefs.getFloat("gainDb", 40.2f); }
    float volume() { return prefs.getFloat("volume", 0.5f); }
    boolean bias() { return prefs.getBoolean("bias", false); }
    int ppm() { return prefs.getInt("ppm", 0); }
    int squelch() { return prefs.getInt("squelch", 0); }
    boolean stereoOn() { return prefs.getBoolean("stereo", true); }
    int deemph() { return prefs.getInt("deemph", 50); }
    int nr() { return prefs.getInt("nr", 0); }
    boolean nb() { return prefs.getBoolean("nb", false); }
    boolean sam() { return prefs.getBoolean("sam", false); }
    boolean adaptiveFm() { return prefs.getBoolean("adaptiveFm", true); }
    boolean fmEq() { return prefs.getBoolean("fmEq", true); }
    boolean fmIms() { return prefs.getBoolean("fmIms", true); }
    boolean softMute() { return prefs.getBoolean("softMute", false); }
    double multipath, usn, offsetKhz;
    int fmBwNow;

    void applyAll() {
        int g = gainAuto() ? -1 : Math.round(gainDb() * 10);
        float v = volume(); boolean b = bias(); int p = ppm(); double sq = squelch(); boolean st = stereoOn(); int de = deemph();
        int n = nr(); boolean nbOn = nb(), samOn = sam(), afm = adaptiveFm(); boolean m = muted;
        boolean eq = fmEq(), ims = fmIms(), sm = softMute();
        worker.execute(() -> {
            if (h == 0) return;
            Native.setGain(h, g); Native.setBias(h, b); Native.setPpm(h, p); Native.setVolume(h, v); Native.setMuted(h, m);
            Native.setSquelch(h, sq); Native.setStereo(h, st); Native.setDeemphasis(h, de);
            Native.setNoiseReduction(h, n); Native.setNoiseBlanker(h, nbOn); Native.setSyncAm(h, samOn); Native.setAdaptiveFm(h, afm);
            Native.setFmEq(h, eq); Native.setFmIms(h, ims); Native.setSoftmute(h, sm);
        });
    }

    void setVolume(float v) {
        prefs.edit().putFloat("volume", v).apply();
        worker.execute(() -> { if (h != 0) Native.setVolume(h, v); });
    }
    void setMuted(boolean m) {
        muted = m;
        worker.execute(() -> { if (h != 0) Native.setMuted(h, m); });
        changed();
    }

    // ---------------- USB ----------------
    private UsbDevice findDevice() {
        UsbManager m = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        for (UsbDevice d : m.getDeviceList().values()) if (KnownDevices.isKnown(d.getVendorId(), d.getProductId())) return d;
        return null;
    }

    private final BroadcastReceiver usbReceiver = new BroadcastReceiver() {
        @Override public void onReceive(Context c, Intent i) {
            String a = i.getAction();
            if (ACTION_PERMISSION.equals(a)) {
                if (i.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) openDevice();
                else { deviceState = DeviceState.PERMISSION; changed(); }
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(a)) {
                UsbDevice d = i.getParcelableExtra(UsbManager.EXTRA_DEVICE);
                if (d != null && usbDevice != null && d.getDeviceName().equals(usbDevice.getDeviceName())) {
                    deviceState = DeviceState.LOST;
                    close();
                    changed();
                }
            }
        }
    };
    private boolean registered;

    void connect() {
        if (!registered) {
            IntentFilter f = new IntentFilter(ACTION_PERMISSION);
            f.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
            if (Build.VERSION.SDK_INT >= 33) ctx.registerReceiver(usbReceiver, f, Context.RECEIVER_NOT_EXPORTED);
            else ctx.registerReceiver(usbReceiver, f);
            registered = true;
        }
        if (deviceState == DeviceState.READY || deviceState == DeviceState.CONNECTING) return;
        UsbDevice d = findDevice();
        if (d == null) { deviceState = DeviceState.NONE; changed(); return; }
        UsbManager m = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        usbDevice = d;
        if (!m.hasPermission(d)) {
            deviceState = DeviceState.PERMISSION;
            int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0;
            m.requestPermission(d, PendingIntent.getBroadcast(ctx, 0, new Intent(ACTION_PERMISSION).setPackage(ctx.getPackageName()), flags));
            changed();
            return;
        }
        openDevice();
    }

    private void openDevice() {
        UsbManager m = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        UsbDevice d = usbDevice != null ? usbDevice : findDevice();
        if (d == null) { deviceState = DeviceState.NONE; changed(); return; }
        deviceState = DeviceState.CONNECTING;
        changed();
        worker.execute(() -> {
            closeNative();
            UsbDeviceConnection c = m.openDevice(d);
            long handle = 0;
            String err = "open";
            if (c != null) {
                handle = Native.open(c.getFileDescriptor());
                err = Native.lastError();
                if (handle == 0) c.close();
            }
            long hh = handle; String e = err; UsbDeviceConnection cc = hh != 0 ? c : null;
            ui.post(() -> {
                conn = cc; h = hh;
                if (hh != 0) {
                    deviceState = DeviceState.READY;
                    applyAll();
                    tune(freq, mode, false);
                    RadioService.start(ctx);
                } else { deviceState = DeviceState.BUSY; deviceError = e; }
                changed();
            });
        });
    }

    private void closeNative() {
        if (h != 0) { Native.close(h); h = 0; }
        if (conn != null) { conn.close(); conn = null; }
    }

    void close() {
        Native.cancel();
        RadioService.stop(ctx);
        worker.execute(this::closeNative);
    }

    // ---------------- tuning ----------------
    /** mode < 0 keeps the current mode */
    void tune(long f, int newMode, boolean announce) {
        f = Math.max(500_000, Math.min(f, 1_766_000_000L));
        if (recordingPath != null && f != freq) toggleRecording();
        freq = f;
        if (newMode >= 0 && newMode != mode) { mode = newMode; bw = Band.DEFAULT_BW[mode]; }
        prefs.edit().putLong("freq", freq).putInt("mode", mode).putInt("bw", bw).apply();
        ps = ""; rt = ""; ptyName = ""; clock = ""; rdsSynced = false; lastAnnouncedPs = "";
        long ff = f; int mm = decoder >= 0 ? decoder : mode, bb = decoder >= 0 ? 0 : bw;
        worker.execute(() -> {
            if (h == 0) return;
            Native.setMode(h, mm, bb);
            Native.tune(h, (int) ff);
            Native.resetRds(h);
        });
        if (announce) say(Band.format(f) + (newMode >= 0 && decoder < 0 ? ", " + Band.MODES[mode] : ""));
        changed();
    }

    /** typed frequency: choose mode and step from the band plan */
    void tuneSmart(long f) {
        if (decoder >= 0 && decoder != Native.DAB) dropDecoder();
        int m = Band.bandMode(f);
        boolean keep = (mode == Native.WFM && m == Native.WFM) || (mode != Native.WFM && m != Native.WFM && !(f < 30_000_000 && mode == Native.NFM));
        tune(f, keep ? -1 : m, true);
        setStep(Band.stepFor(f, mode));
    }

    void setMode(int m) { dropDecoder(); tune(freq, m, true); setStep(Band.stepFor(freq, m)); }
    /** leave a decoder without retuning (the caller tunes an analog station next) */
    private void dropDecoder() {
        if (decoder < 0) return;
        decoder = -1;
        if (prefs.getBoolean("gainManualBeforeDecoder", false)) { prefs.edit().remove("gainManualBeforeDecoder").putBoolean("gainAuto", false).apply(); applyAll(); }
    }
    void setBandwidth(int b) {
        if (decoder >= 0) return;
        bw = b;
        prefs.edit().putInt("bw", b).apply();
        int mm = mode;
        worker.execute(() -> { if (h != 0) Native.setMode(h, mm, b); });
        changed();
    }
    void setStep(int s) { step = s; prefs.edit().putInt("step", s).apply(); changed(); }

    void stepBy(int dir) {
        long f = freq + (long) dir * step;
        long g = (f / step) * step + (dir < 0 && f % step != 0 ? step : 0);
        tune(Math.max(100_000, g), -1, true);
    }

    // ---------------- polling ----------------
    private void poll() {
        ui.postDelayed(this::poll, 500);
        if (h == 0 || deviceState != DeviceState.READY || busy) return;
        worker.execute(() -> {
            long hh = h;
            if (hh == 0 || busy) return;
            if (!Native.alive(hh)) { ui.post(() -> { deviceState = DeviceState.LOST; close(); changed(); }); return; }
            if (decoder >= 0) { pollDecoder(hh); return; }
            double[] s = Native.status(hh);
            String r = Native.rds(hh);
            ui.post(() -> {
                level = s[0]; snr = s[1]; stereo = s[3] > 0; overload = s[5] > 0;
                if (s.length >= 12) { multipath = s[8]; usn = s[9]; offsetKhz = s[10]; fmBwNow = (int) s[11]; }
                try {
                    JSONObject o = new JSONObject(r);
                    rdsSynced = o.optInt("synced") > 0;
                    String p = o.optString("ps").trim();
                    ps = p;
                    rt = o.optString("rt").trim();
                    int pt = o.optInt("pty", -1);
                    ptyName = rdsSynced && pt > 0 ? Band.pty(pt) : "";
                    clock = o.optString("ct");
                    if (!p.isEmpty() && !p.equals(lastAnnouncedPs)) { lastAnnouncedPs = p; say(p); }
                } catch (Exception ignored) { }
                changed();
            });
        });
    }

    String statusText() {
        StringBuilder b = new StringBuilder();
        b.append(Band.format(freq)).append(", ").append(Band.MODES[mode]);
        if (!ps.isEmpty()) b.append(", ").append(ps);
        b.append(". ").append(str(R.string.signal_fmt, Math.round(snr)));
        if (mode == Native.WFM && stereo) b.append(", ").append(str(R.string.stereo));
        if (overload) b.append(", ").append(str(R.string.overload));
        if (mode == Native.WFM && snr >= 6) b.append(", ").append(str(R.string.fm_quality_fmt, Math.round(multipath), Math.round(usn),
            String.format(Locale.US, "%+.1f", offsetKhz), Band.formatBw(fmBwNow)));
        if (!ptyName.isEmpty()) b.append(". ").append(ptyName);
        if (!rt.isEmpty()) b.append(". ").append(rt);
        return b.toString();
    }

    // ---------------- long tasks ----------------
    interface SweepDone { void done(float[] bins, double first, double bin); }

    private void sweep(double start, double stop, double res, String label, SweepDone d) {
        busy = true; busyText = label; progress = 0;
        changed();
        worker.execute(() -> {
            if (h == 0) { ui.post(() -> { busy = false; changed(); }); return; }
            Native.setMuted(h, true);
            double[] g = new double[2];
            float[] bins = Native.sweep(h, start, stop, res, g, pct -> ui.post(() -> { progress = pct; changed(); }));
            ui.post(() -> d.done(bins, g[0], g[1]));
        });
    }

    private void finishBusy(boolean retune) {
        busy = false;
        worker.execute(() -> { if (h != 0) Native.setMuted(h, muted); });
        if (retune) tune(freq, mode, false);
        changed();
    }

    void cancelBusy() { cancelFlag = true; Native.cancel(); }

    /** spectrum analyser: one sweep of a range; bins in dBFS, first bin centre and bin width in Hz */
    void spectrum(double start, double stop, SweepDone d) {
        if (busy || h == 0) return;
        dropDecoder();
        double res = Math.max(1_000, (stop - start) / 2_000);
        sweep(start, stop, res, str(R.string.act_spectrum), (bins, first, bin) -> { finishBusy(true); d.done(bins, first, bin); });
    }

    /** seek the next station in the given direction over the whole range (0.5–1766 MHz) */
    void seek(int dir) {
        if (busy) return;
        dropDecoder();
        if (busy || h == 0) return;
        seekWindow(freq, dir, freq);
    }

    private void seekWindow(double from, int dir, double origin) {
        final double hfEdge = 30e6, minF = 500e3, maxF = 1_766e6;
        boolean isHF = dir > 0 ? from < hfEdge : from <= hfEdge;
        double width = isHF ? 1.5e6 : 8e6;
        double lo, hi;
        if (dir > 0) { lo = from; hi = Math.min(from + width, isHF ? hfEdge : maxF); }
        else { hi = from; lo = Math.max(from - width, isHF ? minF : hfEdge); }
        double res = isHF ? 500 : 5_000;
        String label = str(dir > 0 ? R.string.seek_up : R.string.seek_down) + " " + Band.format((long) (dir > 0 ? hi : lo));
        final double flo = lo, fhi = hi;
        sweep(Math.max(100e3, lo - 30_000), hi + 30_000, res, label, (bins, first, bin) -> {
            double found = -1;
            if (bins.length > 0) {
                float[] fl = Band.floor(bins, (int) ((isHF ? 200_000 : 2_000_000) / bin));
                double minSep = Math.max(Band.raster(origin) * 0.6, 3_000);
                int i = 0;
                while (i < bins.length) {
                    double f0 = first + (i + 0.5) * bin;
                    boolean fm = f0 >= 87.5e6 && f0 < 108e6;
                    float thr = fm ? 15 : 12;
                    if (bins[i] - fl[i] < thr) { i++; continue; }
                    int j = i, pk = i;
                    while (j < bins.length && bins[j] - fl[j] > thr - 6) { if (bins[j] > bins[pk]) pk = j; j++; }
                    double f = first + (pk + 0.5) * bin, w = (j - i) * bin;
                    i = j + 1;
                    if (f < minF || Band.isSpur(f, w) || Band.isDigital(f) || w > 300_000) continue;
                    double ras = Band.raster(f), sn = Math.rint(f / ras) * ras;
                    if (sn < flo - 1 || sn > fhi + 1) continue;
                    if (dir > 0 ? sn <= origin + minSep : sn >= origin - minSep) continue;
                    if (found < 0 || (dir > 0 ? sn < found : sn > found)) found = sn;
                }
            }
            if (found > 0) {
                busy = false;
                worker.execute(() -> { if (h != 0) Native.setMuted(h, muted); });
                int m = Band.bandMode(found);
                tune(Math.round(found), m, true);
                setStep(Band.stepFor(found, m));
                return;
            }
            boolean atEnd = dir > 0 ? fhi >= maxF - 1 : flo <= minF + 1;
            if (Native.cancelled() || atEnd) {
                finishBusy(true);
                say(str(R.string.no_station));
                return;
            }
            seekWindow(dir > 0 ? fhi : flo, dir, origin);
        });
    }

    /** FM band scan with RDS station names */
    void scanFM() {
        if (busy) return;
        dropDecoder();
        if (busy || h == 0) return;
        long prevF = freq; int prevM = mode;
        sweep(87.5e6, 108.1e6, 5_000, str(R.string.scanning), (bins, first, bin) -> {
            if (bins.length == 0) { finishBusy(true); return; }
            float[] fl = Band.floor(bins, (int) (2_000_000 / bin));
            List<double[]> levels = new ArrayList<>();
            for (double f = 87_600_000; f <= 108_000_000; f += 100_000) {
                int a = (int) ((f - 60_000 - first) / bin), b = (int) ((f + 60_000 - first) / bin);
                float mx = -200, fv = 0;
                for (int k = Math.max(0, a); k <= Math.min(bins.length - 1, b); k++) if (bins[k] > mx) { mx = bins[k]; fv = fl[k]; }
                levels.add(new double[]{f, mx - fv});
            }
            List<double[]> cands = new ArrayList<>();
            for (int k = 0; k < levels.size(); k++) {
                double l = levels.get(k)[1];
                if (l > 15 && (k == 0 || l >= levels.get(k - 1)[1]) && (k == levels.size() - 1 || l >= levels.get(k + 1)[1])) cands.add(levels.get(k));
            }
            busyText = str(R.string.reading_rds);
            changed();
            worker.execute(() -> {
                List<Station> found = new ArrayList<>();
                if (h != 0) Native.setMode(h, Native.WFM, Band.DEFAULT_BW[Native.WFM]);
                for (int n = 0; n < cands.size() && !Native.cancelled() && h != 0; n++) {
                    double[] c = cands.get(n);
                    Native.tune(h, (int) c[0]);
                    Native.resetRds(h);
                    String name = readPs();
                    Station s = new Station(); s.freq = (long) c[0]; s.mode = Native.WFM; s.name = name; s.level = c[1];
                    found.add(s);
                    int nn = n;
                    ui.post(() -> {
                        progress = (nn + 1) * 100 / Math.max(1, cands.size());
                        if (!name.isEmpty()) say(Band.format(s.freq) + " " + name);
                        changed();
                    });
                }
                ui.post(() -> {
                    stations.clear(); stations.addAll(found); save("stations.json", stations);
                    freq = prevF; mode = prevM; bw = Band.DEFAULT_BW[prevM];
                    finishBusy(true);
                    say(str(R.string.found_n, found.size()));
                });
            });
        });
    }

    /** reads the RDS programme service name (up to ~4.5 s); worker thread */
    private String readPs() {
        String ps = "";
        for (int t = 1; t <= 45 && !Native.cancelled() && h != 0; t++) {
            try { Thread.sleep(100); } catch (InterruptedException e) { break; }
            try {
                JSONObject o = new JSONObject(Native.rds(h));
                ps = o.optString("ps").trim();
                if (!ps.isEmpty() && t > 12 && o.optInt("groups") > 10) break;
                if (t == 20 && o.optInt("synced") == 0 && o.optInt("groups") == 0) break;
            } catch (Exception ignored) { }
        }
        return ps;
    }

    static final String[] AM_BANDS = {"lw", "mw", "sw"};
    /** AM band scan: long wave, medium wave or short-wave broadcast bands */
    void scanAM(String band) {
        if (busy) return;
        dropDecoder();
        if (busy || h == 0) return;
        double[][] ranges; int spacing;
        if ("lw".equals(band)) { ranges = new double[][]{{153e3, 279e3}}; spacing = 9000; }
        else if ("mw".equals(band)) { ranges = new double[][]{{531e3, 1602e3}}; spacing = 9000; }
        else {
            ranges = new double[][]{{2300e3, 2495e3}, {3200e3, 3400e3}, {3900e3, 4000e3}, {4750e3, 5060e3}, {5900e3, 6200e3}, {7200e3, 7450e3},
                {9400e3, 9900e3}, {11600e3, 12100e3}, {13570e3, 13870e3}, {15100e3, 15800e3}, {17480e3, 17900e3},
                {18900e3, 19020e3}, {21450e3, 21850e3}, {25670e3, 26100e3}};
            spacing = 5000;
        }
        double lo = ranges[0][0], hi = ranges[ranges.length - 1][1];
        sweep(lo - 20_000, hi + 20_000, 500, str(R.string.scanning), (bins, first, bin) -> {
            List<Station> out = new ArrayList<>();
            if (bins.length > 0) {
                float[] fl = Band.floor(bins, (int) (100_000 / bin));
                for (double[] r : ranges) {
                    for (double f = Math.ceil(r[0] / spacing) * spacing; f <= r[1]; f += spacing) {
                        int a = (int) ((f - 700 - first) / bin), b = (int) ((f + 700 - first) / bin);
                        if (a < 0 || b >= bins.length) continue;
                        float mx = -200, fv = 0;
                        for (int k = a; k <= b; k++) if (bins[k] > mx) { mx = bins[k]; fv = fl[k]; }
                        double s = mx - fv;
                        if (s > 8 && !Band.isSpur(f, 0)) {
                            Station st = new Station(); st.freq = Math.round(f); st.mode = Native.AM; st.level = s;
                            st.name = String.format(Locale.US, "%.0f dB", s);
                            out.add(st);
                        }
                    }
                }
            }
            stations.clear(); stations.addAll(out); save("stations.json", stations);
            finishBusy(true);
            say(str(R.string.found_n, out.size()));
        });
    }

    /**
     * Mobile-network presence (no traffic, no identities): sweeps the cellular downlink bands in reach
     * of the V4 and labels each occupied block by its width only, like the Mac app.
     */
    void scanMobile() {
        if (busy) return;
        dropDecoder();
        if (busy || h == 0) return;
        sweep(758e6, 960e6, 15_000, str(R.string.scanning_mobile), (bins, first, bin) -> {
            List<Station> out = new ArrayList<>();
            if (bins != null && bins.length > 8) {
                int w = Math.max(16, (int) (2_000_000 / bin));
                float[] floor = new float[bins.length];
                for (int a = 0; a < bins.length; a += w) {
                    int z = Math.min(bins.length, a + w);
                    float[] c = java.util.Arrays.copyOfRange(bins, Math.max(0, a - w), Math.min(bins.length, z + w));
                    java.util.Arrays.sort(c);
                    for (int k = a; k < z; k++) floor[k] = c[c.length / 4];
                }
                int bridge = Math.max(1, (int) (250_000 / bin));
                int i = 0;
                while (i < bins.length) {
                    if (bins[i] - floor[i] <= 8) { i++; continue; }
                    int j = i, pk = i, gap = 0, k = i;
                    for (; k < bins.length; k++) {
                        if (bins[k] - floor[k] > 8) { if (bins[k] > bins[pk]) pk = k; j = k; gap = 0; }
                        else if (++gap > bridge) break;
                    }
                    double width = (j - i + 1) * bin;
                    double fc = width > 1_000_000 ? first + ((i + j) / 2.0 + 0.5) * bin : first + (pk + 0.5) * bin;
                    double mhz = fc / 1e6;
                    int band = mhz >= 758 && mhz <= 788 ? R.string.mob_700 : mhz >= 791 && mhz <= 821 ? R.string.mob_800 : mhz >= 925 && mhz <= 960 ? R.string.mob_900 : 0;
                    if (band != 0) {
                        String tech = width < 300_000 ? str(R.string.mob_gsm)
                            : width < 2_500_000 ? ctx.getString(R.string.mob_khz, width / 1e3) : ctx.getString(R.string.mob_mhz, width / 1e6);
                        Station s = new Station();
                        s.freq = Math.round(fc); s.mode = Native.NFM; s.level = bins[pk] - floor[pk]; s.info = true;
                        s.name = str(band) + " · " + tech;
                        out.add(s);
                    }
                    i = k + 1;
                }
            }
            stations.clear(); stations.addAll(out); save("stations.json", stations);
            finishBusy(true);
            say(ctx.getString(R.string.mobile_found, out.size()));
        });
    }

    /** everything the receiver can tune: HF 0.5–30 MHz and/or VHF/UHF 30–1766 MHz, FM names from RDS */
    void scanAll(boolean hf, boolean vhf) {
        if (busy) return;
        dropDecoder();
        if (busy || h == 0) return;
        long prevF = freq; int prevM = mode;
        List<Station> results = new ArrayList<>();
        Runnable finish = () -> {
            results.sort((a, b) -> Long.compare(a.freq, b.freq));
            List<Station> fm = new ArrayList<>();
            for (Station s : results) if (s.mode == Native.WFM && s.freq >= 87_500_000 && s.freq < 108_000_000) fm.add(s);
            busyText = str(R.string.reading_rds); progress = 0; changed();
            worker.execute(() -> {
                if (h != 0) Native.setMode(h, Native.WFM, Band.DEFAULT_BW[Native.WFM]);
                for (int n = 0; n < fm.size() && !Native.cancelled() && h != 0; n++) {
                    Station s = fm.get(n);
                    Native.tune(h, (int) s.freq);
                    Native.resetRds(h);
                    String name = readPs();
                    int nn = n;
                    ui.post(() -> { s.name = name; progress = (nn + 1) * 100 / fm.size(); if (!name.isEmpty()) say(Band.format(s.freq) + " " + name); changed(); });
                }
                ui.post(() -> {
                    for (Station s : results) if (s.name.isEmpty()) s.name = Band.bandName(s.freq);
                    stations.clear(); stations.addAll(results); save("stations.json", stations);
                    freq = prevF; mode = prevM; bw = Band.DEFAULT_BW[prevM];
                    finishBusy(true);
                    say(str(R.string.found_n, results.size()));
                });
            });
        };
        Runnable vhfStage = () -> {
            if (!vhf || Native.cancelled()) { finish.run(); return; }
            sweep(30e6, 1766e6, 5_000, str(R.string.scanning) + " 30–1766 MHz", (bins, first, bin) -> {
                collect(results, bins, first, bin, 2_000_000);
                finish.run();
            });
        };
        if (hf) sweep(500e3, 30e6, 500, str(R.string.scanning) + " 0.5–30 MHz", (bins, first, bin) -> { collect(results, bins, first, bin, 200_000); vhfStage.run(); });
        else vhfStage.run();
    }

    private void collect(List<Station> results, float[] bins, double first, double bin, double window) {
        if (bins.length == 0) return;
        float[] fl = Band.floor(bins, (int) (window / bin));
        float thr = 12;
        int i = 0;
        while (i < bins.length) {
            if (bins[i] - fl[i] < thr) { i++; continue; }
            int j = i, pk = i;
            while (j < bins.length && bins[j] - fl[j] > thr - 6) { if (bins[j] > bins[pk]) pk = j; j++; }
            double f = first + (pk + 0.5) * bin, w = (j - i) * bin;
            i = j + 1;
            if (f < 500_000 || Band.isSpur(f, w) || Band.isDigital(f) || w > 300_000) continue;
            double ras = Band.raster(f), sn = Math.rint(f / ras) * ras;
            Station s = new Station(); s.freq = Math.round(sn); s.mode = Band.bandMode(sn); s.level = bins[pk] - fl[pk];
            boolean dup = false;
            for (Station o : results) if (o.freq == s.freq) { dup = true; if (o.level < s.level) o.level = s.level; break; }
            if (!dup) results.add(s);
        }
    }

    void optimizeGain() {
        if (busy || h == 0) return;
        busy = true; busyText = str(R.string.optimizing); progress = 0; changed();
        worker.execute(() -> {
            int g = h != 0 ? Native.optimizeGain(h) : -1;
            ui.post(() -> {
                busy = false;
                if (g >= 0) {
                    prefs.edit().putBoolean("gainAuto", false).putFloat("gainDb", g / 10f).apply();
                    say(str(R.string.gain_set, String.format(Locale.US, "%.1f", g / 10.0)));
                }
                changed();
            });
        });
    }

    // ---------------- decoders ----------------
    /** a decoded thing kept live: aircraft, ship, sensor */
    static final class Live {
        int kind; long id; String title = "", text = ""; double lat, lon, v1, v2, v3; boolean pos; long updated;
    }
    static final class Msg { long time; String tag, text; Msg(long t, String g, String x) { time = t; tag = g; text = x; } }
    static final class DabService { int sid; String label = ""; int bitrate; boolean plus; long freq; String block = ""; }
    static final class Picture { int ch, apid, width, rows; }

    /** running decoder (Native.ADSB…), -1 = listening to analog audio */
    int decoder = -1;
    final java.util.Map<Long, Live> aircraft = new java.util.LinkedHashMap<>();
    final java.util.Map<Long, Live> ships = new java.util.LinkedHashMap<>();
    final java.util.Map<String, Live> sensors = new java.util.TreeMap<>();
    final List<Msg> messages = new ArrayList<>();
    // DAB
    String dabEnsemble = "", dabDls = "", dabAudio = "";
    int dabSync, dabQuality, dabSelected;
    final List<DabService> dabServices = new ArrayList<>();
    final List<DabService> dabFound = new ArrayList<>();   // all blocks from the last scan
    private String dabDlsSpoken = "";
    // weather satellite
    final List<Picture> pictures = new ArrayList<>();
    private int satTick;

    static boolean isDecoderMode(int m) { return m >= Native.ADSB; }

    void enterDecoder(int m) {
        if (!(m == Native.ADSB || m == Native.AIS || m == Native.APRS || m == Native.ISM || m == Native.LRPT || m == Native.SONDE || m == Native.DAB)) return;
        if (recordingPath != null) toggleRecording();
        if (decoder < 0) prefs.edit().putLong("analogFreq", freq).putInt("analogMode", mode).putInt("analogBw", bw).putInt("analogStep", step).apply();
        decoder = m;
        aircraft.clear(); ships.clear(); sensors.clear(); messages.clear(); pictures.clear();
        dabServices.clear(); dabEnsemble = ""; dabDls = ""; dabAudio = ""; dabSync = 0; dabDlsSpoken = "";
        // digital decoders need full sensitivity: automatic gain while decoding
        if (!gainAuto()) { prefs.edit().putBoolean("gainManualBeforeDecoder", true).putBoolean("gainAuto", true).apply(); applyAll(); }
        long home = Native.modeHomeFreq(m) & 0xffffffffL;
        if (m == Native.DAB) {
            long f = prefs.getLong("dabFreq", 0);
            dabSelected = prefs.getInt("dabSid", 0);
            if (f > 0) { tune(f, -1, false); int sid = dabSelected; worker.execute(() -> { if (h != 0) Native.dabSelect(h, sid); }); }
            else if (!dabFound.isEmpty()) playDab(dabFound.get(0), false);
            else { tune(dabFreq(0), -1, false); scanDab(); }
        } else if (m == Native.APRS) tune(144_800_000L, -1, false);
        else tune(home > 0 ? home : freq, -1, false);
        say(decoderTitle(m));
        changed();
    }

    void leaveDecoder() {
        if (decoder < 0) return;
        decoder = -1;
        if (prefs.getBoolean("gainManualBeforeDecoder", false)) { prefs.edit().remove("gainManualBeforeDecoder").putBoolean("gainAuto", false).apply(); applyAll(); }
        long f = prefs.getLong("analogFreq", 96_200_000L);
        int m = prefs.getInt("analogMode", Native.WFM);
        tune(f, m, false);
        int b = prefs.getInt("analogBw", 0);
        if (b > 0) setBandwidth(b);
        int st = prefs.getInt("analogStep", 0);
        if (st > 0) setStep(st);
        changed();
    }

    String decoderTitle(int m) {
        switch (m) {
            case Native.ADSB: return str(R.string.act_aircraft);
            case Native.AIS: return str(R.string.act_ships);
            case Native.APRS: return str(R.string.act_aprs);
            case Native.ISM: return str(R.string.act_sensors);
            case Native.LRPT: return str(R.string.act_satellite);
            case Native.SONDE: return str(R.string.act_sondes);
            case Native.DAB: return str(R.string.act_dab);
            default: return "";
        }
    }

    /** worker thread */
    private void pollDecoder(long hh) {
        double[] s = Native.status(hh);
        String items = Native.pollItems(hh);
        String dab = decoder == Native.DAB ? Native.dabStatus(hh) : null;
        List<Picture> pics = null;
        if (decoder == Native.LRPT && (++satTick % 4) == 0) {
            pics = new ArrayList<>();
            for (int ch = 0; ch < 3; ch++) {
                int[] in = Native.imageInfo(hh, ch);
                if (in[0] > 0 && in[2] > 0) { Picture p = new Picture(); p.ch = ch; p.width = in[0]; p.apid = in[1]; p.rows = in[2]; pics.add(p); }
            }
        }
        final List<Picture> fp = pics;
        ui.post(() -> {
            level = s[0]; snr = s[1]; stereo = false; overload = s[5] > 0;
            mergeItems(items);
            if (dab != null) mergeDab(dab);
            if (fp != null) { pictures.clear(); pictures.addAll(fp); }
            changed();
        });
    }

    private void mergeItems(String json) {
        long now = System.currentTimeMillis();
        try {
            JSONArray a = new JSONArray(json);
            for (int i = 0; i < a.length(); i++) {
                JSONObject o = a.getJSONObject(i);
                int k = o.optInt("k");
                long id = o.optLong("id");
                String ti = o.optString("ti"), tx = o.optString("tx");
                boolean pos = (o.optInt("f") & 1) != 0;
                if (k == 1 || k == 2) {   // aircraft / ship: merge by id
                    java.util.Map<Long, Live> m = k == 1 ? aircraft : ships;
                    Live l = m.remove(id);
                    if (l == null) { l = new Live(); l.kind = k; l.id = id; }
                    if (!ti.isEmpty()) l.title = ti;
                    if (!tx.isEmpty()) l.text = tx;
                    double v1 = o.optDouble("v1"), v2 = o.optDouble("v2"), v3 = o.optDouble("v3");
                    if (k == 1) { if (v1 != 0) l.v1 = v1; if (v2 != 0) { l.v2 = v2; l.v3 = v3; } }
                    else { if (v1 >= 0) l.v1 = v1; if (v2 >= 0) l.v2 = v2; if (v3 >= 0 && v3 < 360) l.v3 = v3; }
                    if (pos) { l.lat = o.optDouble("la"); l.lon = o.optDouble("lo"); l.pos = true; }
                    l.updated = now;
                    m.put(id, l);   // re-insert: newest last
                } else if (k == 4) {      // sensor
                    String key = ti + "#" + id;
                    Live l = new Live(); l.kind = k; l.id = id; l.title = ti; l.text = tx; l.v1 = o.optDouble("v1"); l.v2 = o.optDouble("v2"); l.updated = now;
                    sensors.put(key, l);
                    addMsg(now, ti, tx);
                } else addMsg(now, ti, tx);   // sondes, APRS, log lines
            }
        } catch (Exception ignored) { }
        aircraft.values().removeIf(l -> now - l.updated > 60_000);
        ships.values().removeIf(l -> now - l.updated > 600_000);
    }

    private void addMsg(long t, String tag, String text) {
        messages.add(0, new Msg(t, tag, text));
        while (messages.size() > 500) messages.remove(messages.size() - 1);
    }

    private void mergeDab(String json) {
        try {
            JSONObject o = new JSONObject(json);
            if (o.optInt("on") == 0) return;
            dabSync = o.optInt("sync");
            dabEnsemble = o.optString("ens");
            int sel = o.optInt("sel");
            if (sel != 0) dabSelected = sel;
            dabDls = o.optString("dls");
            dabAudio = o.optString("au");
            dabQuality = o.optInt("q");
            JSONArray sv = o.optJSONArray("sv");
            dabServices.clear();
            if (sv != null) for (int i = 0; i < sv.length(); i++) {
                JSONObject x = sv.getJSONObject(i);
                DabService d = new DabService();
                d.sid = x.optInt("sid"); d.label = x.optString("l").trim(); d.bitrate = x.optInt("br"); d.plus = x.optInt("p") == 1;
                d.freq = freq; d.block = dabBlock(freq);
                dabServices.add(d);
            }
            if (!dabDls.isEmpty() && !dabDls.equals(dabDlsSpoken)) { dabDlsSpoken = dabDls; if (prefs.getBoolean("announceDls", false)) say(dabDls); }
        } catch (Exception ignored) { }
    }

    static long dabFreq(int i) { return Native.dabChannelFreq(i) & 0xffffffffL; }
    static String dabBlock(long f) {
        int n = Native.dabChannelCount();
        for (int i = 0; i < n; i++) if (dabFreq(i) == f) return Native.dabChannelName(i);
        return Band.format(f);
    }

    DabService currentDab() {
        for (DabService d : dabServices) if (d.sid == dabSelected) return d;
        for (DabService d : dabFound) if (d.sid == dabSelected && d.freq == freq) return d;
        return null;
    }

    void playDab(DabService s, boolean announce) {
        if (decoder != Native.DAB) {
            if (decoder < 0) prefs.edit().putLong("analogFreq", freq).putInt("analogMode", mode).putInt("analogBw", bw).putInt("analogStep", step).apply();
            decoder = Native.DAB;
        }
        prefs.edit().putLong("dabFreq", s.freq).putInt("dabSid", s.sid).apply();
        dabSelected = s.sid; dabDls = ""; dabDlsSpoken = "";
        if (freq != s.freq) { dabServices.clear(); dabEnsemble = ""; tune(s.freq, -1, false); }
        int sid = s.sid;
        worker.execute(() -> { if (h != 0) Native.dabSelect(h, sid); });
        if (announce) say(s.label);
        changed();
    }

    void stepDab(int dir) {
        List<DabService> all = dabServices.isEmpty() ? dabFound : dabServices;
        if (all.isEmpty()) return;
        int i = -1;
        for (int k = 0; k < all.size(); k++) if (all.get(k).sid == dabSelected) i = k;
        playDab(all.get(((i + dir) % all.size() + all.size()) % all.size()), true);
    }

    /** Band III scan: every block 5A–13F, keep those carrying an ensemble with its programme list */
    void scanDab() {
        if (busy || h == 0) return;
        if (decoder != Native.DAB) enterDecoder(Native.DAB);
        busy = true; busyText = str(R.string.scanning_dab); progress = 0;
        changed();
        worker.execute(() -> {
            long hh = h;
            if (hh == 0) { ui.post(() -> { busy = false; changed(); }); return; }
            Native.setMuted(hh, true);
            Native.dabSelect(hh, 0);
            List<DabService> found = new ArrayList<>();
            int n = Native.dabChannelCount();
            boolean cancelled = false;
            cancelFlag = false;
            for (int i = 0; i < n && !cancelFlag; i++) {
                long f = dabFreq(i);
                String name = Native.dabChannelName(i);
                Native.tune(hh, (int) f);
                int t = 0, sync = 0;
                JSONObject st = null;
                while (t < 12 && !cancelFlag) { sleep(100); t++; st = parse(Native.dabStatus(hh)); sync = st == null ? 0 : st.optInt("sync"); if (sync >= 1) break; }
                if (sync >= 1) {
                    int last = -1, stable = 0;
                    while (t < 72 && !cancelFlag) {
                        sleep(100); t++;
                        st = parse(Native.dabStatus(hh));
                        JSONArray sv = st == null ? null : st.optJSONArray("sv");
                        int cnt = sv == null ? 0 : sv.length();
                        boolean labelled = cnt > 0;
                        for (int k = 0; k < cnt; k++) if (sv.optJSONObject(k).optString("l").trim().isEmpty()) labelled = false;
                        if (cnt == last && cnt > 0 && labelled && !st.optString("ens").isEmpty()) { if (++stable >= 10) break; }
                        else { stable = 0; last = cnt; }
                    }
                    JSONArray sv = st == null ? null : st.optJSONArray("sv");
                    if (sv != null && sv.length() > 0) {
                        String ens = st.optString("ens");
                        for (int k = 0; k < sv.length(); k++) {
                            JSONObject x = sv.optJSONObject(k);
                            DabService d = new DabService();
                            d.sid = x.optInt("sid"); d.label = x.optString("l").trim(); d.bitrate = x.optInt("br"); d.plus = x.optInt("p") == 1;
                            d.freq = f; d.block = name;
                            found.add(d);
                        }
                        int cnt = sv.length();
                        ui.post(() -> say(str(R.string.dab_block_found, name, ens, cnt)));
                    }
                }
                int pct = (i + 1) * 100 / n;
                ui.post(() -> { progress = pct; changed(); });
            }
            ui.post(() -> {
                busy = false;
                dabFound.clear(); dabFound.addAll(found);
                saveDabFound();
                worker.execute(() -> { if (h != 0) Native.setMuted(h, muted); });
                if (!found.isEmpty()) { say(str(R.string.dab_scan_done, found.size())); playDab(found.get(0), true); }
                else { say(str(R.string.dab_none)); tune(freq, -1, false); }
                changed();
            });
        });
    }
    private volatile boolean cancelFlag;
    private static void sleep(int ms) { try { Thread.sleep(ms); } catch (InterruptedException ignored) { } }
    private static JSONObject parse(String s) { try { return new JSONObject(s); } catch (Exception e) { return null; } }

    private void saveDabFound() {
        try {
            JSONArray a = new JSONArray();
            for (DabService d : dabFound) a.put(new JSONObject().put("sid", d.sid).put("l", d.label).put("br", d.bitrate).put("p", d.plus).put("f", d.freq).put("b", d.block));
            try (FileOutputStream o = new FileOutputStream(file("dab.json"))) { o.write(a.toString().getBytes(StandardCharsets.UTF_8)); }
        } catch (Exception ignored) { }
    }
    private void loadDabFound() {
        try {
            JSONArray a = new JSONArray(new String(Files.readAllBytes(file("dab.json").toPath()), StandardCharsets.UTF_8));
            for (int i = 0; i < a.length(); i++) {
                JSONObject x = a.getJSONObject(i);
                DabService d = new DabService();
                d.sid = x.optInt("sid"); d.label = x.optString("l"); d.bitrate = x.optInt("br"); d.plus = x.optBoolean("p"); d.freq = x.optLong("f"); d.block = x.optString("b");
                dabFound.add(d);
            }
        } catch (Exception ignored) { }
    }

    /** save the satellite pictures received so far as PNG files (Pictures/RTL Radio) */
    void savePictures() {
        if (h == 0 || pictures.isEmpty()) return;
        List<Picture> list = new ArrayList<>(pictures);
        worker.execute(() -> {
            File dir = new File(ctx.getExternalFilesDir(android.os.Environment.DIRECTORY_PICTURES), "");
            dir.mkdirs();
            String stamp = new java.text.SimpleDateFormat("yyyy-MM-dd HH.mm", Locale.US).format(new java.util.Date());
            int saved = 0;
            for (Picture p : list) {
                byte[] px = Native.imageCopy(h, p.ch, p.width, p.rows);
                int rows = px.length / Math.max(1, p.width);
                if (rows == 0) continue;
                int[] argb = new int[p.width * rows];
                for (int i = 0; i < argb.length; i++) { int g = px[i] & 0xff; argb[i] = 0xff000000 | (g << 16) | (g << 8) | g; }
                android.graphics.Bitmap b = android.graphics.Bitmap.createBitmap(argb, p.width, rows, android.graphics.Bitmap.Config.ARGB_8888);
                try (FileOutputStream o = new FileOutputStream(new File(dir, "Meteor " + stamp + " APID " + p.apid + ".png"))) {
                    b.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, o); saved++;
                } catch (Exception ignored) { }
            }
            int n = saved;
            ui.post(() -> say(str(R.string.pictures_saved, n, dir.getAbsolutePath())));
        });
    }

    android.graphics.Bitmap pictureBitmap(Picture p) {
        if (h == 0) return null;
        byte[] px = Native.imageCopy(h, p.ch, p.width, p.rows);
        int rows = px.length / Math.max(1, p.width);
        if (rows == 0) return null;
        int[] argb = new int[p.width * rows];
        for (int i = 0; i < argb.length; i++) { int g = px[i] & 0xff; argb[i] = 0xff000000 | (g << 16) | (g << 8) | g; }
        return android.graphics.Bitmap.createBitmap(argb, p.width, rows, android.graphics.Bitmap.Config.ARGB_8888);
    }

    // ---------------- recording (broadcast listening only) ----------------
    String recordingPath;
    /** WAV recording is offered for broadcast stations only: FM, LW/MW/SW broadcast, DAB+ */
    boolean canRecord() {
        if (h == 0) return false;
        if (decoder == Native.DAB) return true;
        if (decoder >= 0) return false;
        double mhz = freq / 1e6;
        if (mode == Native.WFM) return mhz >= 87.5 && mhz <= 108;
        if (mode == Native.AM) return (mhz >= 0.148 && mhz <= 0.284) || (mhz >= 0.526 && mhz <= 1.607) || Band.isShortwaveBroadcast(mhz);
        return false;
    }
    void toggleRecording() {
        if (recordingPath != null) {
            recordingPath = null;
            worker.execute(() -> { if (h != 0) Native.recordStop(h); });
            say(str(R.string.recording_stopped));
            changed();
            return;
        }
        if (!canRecord()) { say(str(R.string.record_broadcast_only)); return; }
        File dir = ctx.getExternalFilesDir(android.os.Environment.DIRECTORY_MUSIC);
        if (dir == null) return;
        dir.mkdirs();
        String name = Band.format(freq) + (ps.isEmpty() ? "" : " " + ps);
        if (decoder == Native.DAB && currentDab() != null) name = currentDab().label;
        name = name.replaceAll("[\\\\/:*?\"<>|]", "-");
        String path = new File(dir, name + " " + new java.text.SimpleDateFormat("yyyy-MM-dd HH.mm.ss", Locale.US).format(new java.util.Date()) + ".wav").getAbsolutePath();
        worker.execute(() -> {
            boolean ok = h != 0 && Native.recordStart(h, path);
            ui.post(() -> { if (ok) { recordingPath = path; say(str(R.string.recording_to, path)); changed(); } });
        });
    }

    // ---------------- stations / memories ----------------
    void saveMemory(String name) {
        Station s = new Station(); s.freq = freq; s.mode = mode; s.name = name.isEmpty() ? ps : name; s.memory = true;
        memories.removeIf(m -> m.freq == s.freq);
        memories.add(s);
        memories.sort((a, b) -> Long.compare(a.freq, b.freq));
        save("memories.json", memories);
        say(str(R.string.saved));
        changed();
    }
    void renameMemory(Station s, String name) {
        if (name.isEmpty()) return;
        s.name = name;
        save("memories.json", memories);
        say(str(R.string.saved));
        changed();
    }
    void deleteMemory(Station s) { memories.remove(s); save("memories.json", memories); say(str(R.string.deleted)); changed(); }
    void play(Station s) { dropDecoder(); tune(s.freq, s.mode, true); setStep(Band.stepFor(s.freq, s.mode)); }
    void listen(long f, int m, int st) { dropDecoder(); tune(f, m, true); setStep(st); }

    private File file(String n) { return new File(ctx.getFilesDir(), n); }
    private void save(String n, List<Station> l) {
        try {
            JSONArray a = new JSONArray();
            for (Station s : l) a.put(s.json());
            try (FileOutputStream o = new FileOutputStream(file(n))) { o.write(a.toString().getBytes(StandardCharsets.UTF_8)); }
        } catch (Exception ignored) { }
    }
    private void load(String n, List<Station> l, boolean mem) {
        try {
            JSONArray a = new JSONArray(new String(Files.readAllBytes(file(n).toPath()), StandardCharsets.UTF_8));
            for (int i = 0; i < a.length(); i++) l.add(Station.of(a.getJSONObject(i), mem));
        } catch (Exception ignored) { }
    }
}
