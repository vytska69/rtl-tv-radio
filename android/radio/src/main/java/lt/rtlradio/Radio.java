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
        long freq; int mode; String name = ""; double level; boolean memory;
        String title() { return name.isEmpty() ? Band.format(freq) : Band.format(freq) + " – " + name; }
        JSONObject json() throws Exception { return new JSONObject().put("f", freq).put("m", mode).put("n", name).put("l", level); }
        static Station of(JSONObject o, boolean mem) {
            Station s = new Station(); s.freq = o.optLong("f"); s.mode = o.optInt("m"); s.name = o.optString("n"); s.level = o.optDouble("l"); s.memory = mem; return s;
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
        freq = f;
        if (newMode >= 0 && newMode != mode) { mode = newMode; bw = Band.DEFAULT_BW[mode]; }
        prefs.edit().putLong("freq", freq).putInt("mode", mode).putInt("bw", bw).apply();
        ps = ""; rt = ""; ptyName = ""; clock = ""; rdsSynced = false; lastAnnouncedPs = "";
        long ff = f; int mm = mode, bb = bw;
        worker.execute(() -> {
            if (h == 0) return;
            Native.setMode(h, mm, bb);
            Native.tune(h, (int) ff);
            Native.resetRds(h);
        });
        if (announce) say(Band.format(f) + (newMode >= 0 ? ", " + Band.MODES[mode] : ""));
        changed();
    }

    /** typed frequency: choose mode and step from the band plan */
    void tuneSmart(long f) {
        int m = Band.bandMode(f);
        boolean keep = (mode == Native.WFM && m == Native.WFM) || (mode != Native.WFM && m != Native.WFM && !(f < 30_000_000 && mode == Native.NFM));
        tune(f, keep ? -1 : m, true);
        setStep(Band.stepFor(f, mode));
    }

    void setMode(int m) { tune(freq, m, true); setStep(Band.stepFor(freq, m)); }
    void setBandwidth(int b) {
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

    void cancelBusy() { Native.cancel(); }

    /** seek the next station in the given direction over the whole range (0.5–1766 MHz) */
    void seek(int dir) {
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

    /** everything the receiver can tune: HF 0.5–30 MHz and/or VHF/UHF 30–1766 MHz, FM names from RDS */
    void scanAll(boolean hf, boolean vhf) {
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
    void deleteMemory(Station s) { memories.remove(s); save("memories.json", memories); say(str(R.string.deleted)); changed(); }
    void play(Station s) { tune(s.freq, s.mode, true); setStep(Band.stepFor(s.freq, s.mode)); }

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
