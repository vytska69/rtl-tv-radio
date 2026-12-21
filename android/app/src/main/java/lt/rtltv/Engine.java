package lt.rtltv;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.speech.tts.TextToSpeech;

import androidx.core.content.ContextCompat;

import org.json.JSONArray;
import org.json.JSONObject;
import org.videolan.libvlc.LibVLC;
import org.videolan.libvlc.Media;
import org.videolan.libvlc.MediaPlayer;
import org.videolan.libvlc.util.VLCVideoLayout;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Date;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

/** App-wide receiver engine (port of the macOS / Windows TVEngine). */
final class Engine {
    enum DeviceState { NONE, PERMISSION, CONNECTING, READY, BUSY, UNSUPPORTED, LOST }
    enum PlayState { IDLE, TUNING, PLAYING, NO_SIGNAL, SCRAMBLED }

    interface Listener { void onEngineChanged(); }
    interface Announcer { void announce(String text); }

    private static Engine inst;
    static Engine get() { return inst; }
    static void init(Context c) { inst = new Engine(c.getApplicationContext()); }

    private static final String ACTION_PERMISSION = "lt.rtltv.USB_PERMISSION";

    final Context ctx;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final List<Listener> listeners = new ArrayList<>();
    Announcer announcer;
    private final SharedPreferences prefs;

    // native
    private volatile long dvb;
    private UsbDeviceConnection conn;
    private UsbDevice usbDevice;
    private int tunedFreq, tunedBw;
    private volatile boolean cancel;
    private final AtomicInteger gen = new AtomicInteger();

    // player
    private LibVLC vlc;
    private MediaPlayer mp;
    private ParcelFileDescriptor readSide;
    private VLCVideoLayout videoLayout;

    // state
    DeviceState deviceState = DeviceState.NONE;
    String deviceError = "";
    final List<Channel> channels = new ArrayList<>();
    String currentId;
    Channel previewChannel;
    PlayState playState = PlayState.IDLE;
    SignalInfo signal = new SignalInfo();
    String recordingPath;
    final Map<String, List<EpgEvent>> epg = new HashMap<>();
    boolean scanning, epgGrabbing;
    int scanProgress, scanMax;
    final List<String> scanLog = new ArrayList<>();
    String epgProgress = "";

    // tuner
    final List<int[]> tunerPlan = new ArrayList<>(); // {freq, bw, channelNumber or 0}
    int tunerIndex;
    boolean tunerSeeking, tunerSpeak, speakSignal;
    final AimTone aimTone = new AimTone();
    /** faster signal polling while the aiming tone is on */
    private void fastPoll() {
        if (!aimTone.running() && !aimVoice) return;
        ui.postDelayed(this::fastPoll, 300);
        if (dvb == 0 || deviceState != DeviceState.READY || boosting) return;
        worker.execute(() -> { long hh = dvb; if (hh == 0) return; SignalInfo s = SignalInfo.parse(Native.signal(hh)); ui.post(() -> { signal = s; aimVoiceSample(s); }); });
    }
    void setAimTone(boolean on) { if (on) { aimTone.start(); fastPoll(); } else aimTone.stop(); }

    /* Voice aiming: every 2 s says the share of error-free TS packets (0-100) and the MER. Unlike the CNR tone it
     * hears multipath notches: at the edge of reception the share jumps from ~0 to ~100 within a few centimetres
     * of antenna movement while the average signal level hardly changes. */
    boolean aimVoice;
    private long avLastPk = -1, avTick;
    private double avGood, avAll, avMer;
    private int avMerN, avLocked, avPolls;
    void setAimVoice(boolean on) {
        aimVoice = on;
        avLastPk = -1; avGood = avAll = avMer = 0; avMerN = avLocked = avPolls = 0; avTick = System.currentTimeMillis();
        if (on) fastPoll();
    }
    private void aimVoiceSample(SignalInfo s) {
        if (!aimVoice) return;
        if (avLastPk >= 0 && s.packets >= avLastPk) {
            double d = s.packets - avLastPk;
            avAll += d; avGood += d * Math.max(0, 1 - s.per);
        }
        avLastPk = s.packets;
        avPolls++;
        if (s.locked) { avLocked++; avMer += s.cnr; avMerN++; }
        long now = System.currentTimeMillis();
        if (now - avTick < 2000) return;
        String text;
        if (avLocked == 0 || avAll < 50) {
            String e = energyText();
            text = e == null ? str(R.string.aim_voice_none) : str(R.string.aim_voice_energy, e);
        }
        else {
            int pct = (int) Math.round(100 * avGood / avAll);
            double mer = avMer / avMerN;
            text = str(R.string.aim_voice_value, pct, String.format(Locale.getDefault(), "%.1f", mer));
        }
        say(text, true);
        avTick = now; avGood = avAll = avMer = 0; avMerN = avLocked = avPolls = 0;
    }
    String manualMessage = "";
    final List<Channel> manualServices = new ArrayList<>();

    private TextToSpeech tts;
    private int unlockedPolls;
    private int epgVersion = -1;

    private Engine(Context c) {
        ctx = c;
        prefs = c.getSharedPreferences("rtltv", Context.MODE_PRIVATE);
        loadChannels();
        loadProfiles();
        loadEpg();
        loadScheduled();
        try { Native.lastError(); android.util.Log.i("rtltv", "native engine loaded"); }
        catch (Throwable t) { android.util.Log.e("rtltv", "native engine failed to load", t); }
        ui.postDelayed(this::poll, 1000);
        ui.postDelayed(this::pollEpg, 4000);
        ui.postDelayed(this::speakTick, 2500);
    }

    void addListener(Listener l) { if (!listeners.contains(l)) listeners.add(l); }
    void removeListener(Listener l) { listeners.remove(l); }
    private void changed() { for (Listener l : new ArrayList<>(listeners)) l.onEngineChanged(); }

    // ---------------- settings ----------------
    SharedPreferences prefs() { return prefs; }
    boolean gainAuto() { return prefs.getBoolean("gainAuto", true); }
    float gainDb() { return prefs.getFloat("gainDb", 40.2f); }
    boolean bias() { return prefs.getBoolean("bias", false); }
    boolean deinterlace() { return prefs.getBoolean("deinterlace", true); }
    boolean announce() { return prefs.getBoolean("announce", true); }
    boolean autoBoost() { return prefs.getBoolean("autoBoost", false); }

    // ---------------- signal boost ----------------
    /** per-frequency receiver profiles (double[18]); worker thread */
    private final java.util.Map<Integer, double[]> profiles = new java.util.HashMap<>();
    /** frequencies with a profile (UI thread copy) */
    java.util.Set<Integer> boostedFreqs = new java.util.HashSet<>();
    private final java.util.Set<Integer> autoBoostTried = new java.util.HashSet<>();
    volatile boolean boosting;
    private long weakSince;

    /** tune with the saved boost profile of this frequency, or normal settings */
    private volatile int lastFreq, lastBw;
    private boolean tuneP(int freq, int bw, int timeout) {
        Native.setTuning(dvb, profiles.get(freq));
        if (freq != lastFreq) { energyDb = -1; energyAt = 0; }
        lastFreq = freq; lastBw = bw;
        return Native.tune(dvb, freq, bw, timeout);
    }

    /* Without DVB-T signal the demodulator gives no quality figure; then every 8 s the channel energy above the
     * receiver noise is measured in SDR mode (~1 s), so a weak multiplex still shows how far it is from lock. */
    volatile double energyDb = -1;
    private long energyAt;
    private void measureEnergyIfNoSignal(long h, SignalInfo s) {
        if (s.has || lastFreq == 0 || scanning || epgGrabbing || boosting) { if (s.has) energyDb = -1; return; }
        long now = System.currentTimeMillis();
        if (now - energyAt < (aimVoice ? 3000 : 8000)) return;
        energyAt = now;
        double e = Native.energy(h, lastFreq, lastBw);
        energyDb = e;
    }
    String energyText() { return energyDb >= 0 ? String.format(Locale.getDefault(), "%.1f", energyDb) : null; }

    private void loadProfiles() {
        try {
            org.json.JSONObject o = new org.json.JSONObject(new String(java.nio.file.Files.readAllBytes(file("boost.json").toPath()), "UTF-8"));
            java.util.Iterator<String> it = o.keys();
            while (it.hasNext()) {
                String k = it.next();
                org.json.JSONArray a = o.getJSONArray(k);
                if (a.length() < 18) continue;
                double[] v = new double[a.length()];
                for (int i = 0; i < v.length; i++) v[i] = a.getDouble(i);
                profiles.put(Integer.parseInt(k), v);
            }
        } catch (Exception ignored) { }
        boostedFreqs = new java.util.HashSet<>(profiles.keySet());
    }

    private void saveProfiles(java.util.Map<Integer, double[]> p) {
        try {
            org.json.JSONObject o = new org.json.JSONObject();
            for (java.util.Map.Entry<Integer, double[]> e : p.entrySet()) {
                org.json.JSONArray a = new org.json.JSONArray();
                for (double d : e.getValue()) a.put(d);
                o.put(String.valueOf(e.getKey()), a);
            }
            java.nio.file.Files.write(file("boost.json").toPath(), o.toString().getBytes("UTF-8"));
        } catch (Exception ignored) { }
    }

    /** optimise the receiver for the current multiplex (1–4 minutes); playback pauses meanwhile */
    void boostSignal(boolean automatic) {
        Channel cur = current();
        if (deviceState != DeviceState.READY || boosting || scanning || cur == null) return;
        int freq = cur.freq, bw = cur.bw;
        autoBoostTried.add(freq);
        boosting = true;
        changed();
        say(str(automatic ? R.string.boost_auto_start : R.string.boost_start), false);
        stopPlayer();
        final int[] lastQ = {0};
        worker.execute(() -> {
            if (dvb == 0) { boosting = false; return; }
            Native.stopStream(dvb);
            tunedFreq = 0;
            double[] out = new double[22];
            int r = Native.boost(dvb, freq, bw, out, pct -> {
                if (pct / 25 > lastQ[0] && pct < 100) { lastQ[0] = pct / 25; ui.post(() -> say(str(R.string.boost_progress, pct), false)); }
            });
            if (r == 1) profiles.put(freq, out);
            java.util.Map<Integer, double[]> snap = new java.util.HashMap<>(profiles);
            ui.post(() -> {
                boosting = false;
                boostedFreqs = new java.util.HashSet<>(snap.keySet());
                if (r == 1) {
                    saveProfiles(snap);
                    say(str(R.string.boost_done, String.format(Locale.US, "%.0f", out[18]), (int) Math.round(out[19] * 100),
                        String.format(Locale.US, "%.0f", out[20]), (int) Math.round(out[21] * 100)), false);
                } else if (r == 0) say(str(R.string.boost_none), false);
                else if (cur.id().equals(currentId)) say(str(R.string.boost_impossible), false);
                if (cur.id().equals(currentId)) play(cur);
                changed();
            });
        });
    }

    void cancelBoost() { Native.cancelBoost(); }

    void resetBoost() {
        Channel cur = current();
        if (cur == null) return;
        worker.execute(() -> {
            profiles.remove(cur.freq);
            tunedFreq = 0;
            java.util.Map<Integer, double[]> snap = new java.util.HashMap<>(profiles);
            ui.post(() -> {
                boostedFreqs = new java.util.HashSet<>(snap.keySet());
                saveProfiles(snap);
                autoBoostTried.remove(cur.freq);
                say(str(R.string.boost_removed), false);
                play(cur);
            });
        });
    }

    private void checkAutoBoost(SignalInfo s) {
        Channel cur = current();
        if (!autoBoost() || boosting || scanning || deviceState != DeviceState.READY || cur == null || cur.isWeakMux()
            || boostedFreqs.contains(cur.freq) || autoBoostTried.contains(cur.freq) || playState == PlayState.IDLE || playState == PlayState.SCRAMBLED) { weakSince = 0; return; }
        boolean weak = s.has && (!s.locked || s.errorPercent() > 3);
        if (!weak) { weakSince = 0; return; }
        long now = System.currentTimeMillis();
        if (weakSince == 0) weakSince = now;
        if (now - weakSince > 10000) { weakSince = 0; boostSignal(true); }
    }
    boolean startLast() { return prefs.getBoolean("startLast", true); }
    String audioLang() { return prefs.getString("audioLang", isLt() ? "lit" : "eng"); }
    static boolean isLt() { return "lt".equals(Locale.getDefault().getLanguage()); }
    String str(int id, Object... a) { return ctx.getString(id, a); }

    // ---------------- USB / device ----------------
    UsbDevice findDevice() {
        UsbManager m = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        for (UsbDevice d : m.getDeviceList().values())
            if (KnownDevices.isKnown(d.getVendorId(), d.getProductId())) return d;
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
                    closeDevice();
                    changed();
                }
            }
        }
    };
    private boolean receiverRegistered;

    void connect() {
        if (!receiverRegistered) {
            IntentFilter f = new IntentFilter(ACTION_PERMISSION);
            f.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
            ContextCompat.registerReceiver(ctx, usbReceiver, f, ContextCompat.RECEIVER_NOT_EXPORTED);
            receiverRegistered = true;
        }
        if (deviceState == DeviceState.READY || deviceState == DeviceState.CONNECTING) return;
        UsbDevice d = findDevice();
        if (d == null) { deviceState = DeviceState.NONE; changed(); return; }
        UsbManager m = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        usbDevice = d;
        if (!m.hasPermission(d)) {
            deviceState = DeviceState.PERMISSION;
            int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0;
            PendingIntent pi = PendingIntent.getBroadcast(ctx, 0, new Intent(ACTION_PERMISSION).setPackage(ctx.getPackageName()), flags);
            m.requestPermission(d, pi);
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
        int gain = gainAuto() ? -1 : Math.round(gainDb() * 10);
        boolean b = bias();
        int ppmNow = ppm();
        worker.execute(() -> {
            closeNative();
            UsbDeviceConnection c = m.openDevice(d);
            long h = 0;
            String err = "open";
            if (c != null) {
                h = Native.open(c.getFileDescriptor(), gain, b);
                err = Native.lastError();
                if (h == 0) c.close();
                else if (ppmNow != 0) Native.setPpm(h, ppmNow);
            }
            long handle = h;
            String e = err;
            UsbDeviceConnection cc = handle != 0 ? c : null;
            ui.post(() -> {
                conn = cc;
                dvb = handle;
                tunedFreq = 0;
                if (handle != 0) { deviceState = DeviceState.READY; resume(); }
                else { deviceState = "unsupported-tuner".equals(e) ? DeviceState.UNSUPPORTED : DeviceState.BUSY; deviceError = e; }
                changed();
            });
        });
    }

    private void closeNative() {
        if (dvb != 0) { Native.stopStream(dvb); Native.close(dvb); dvb = 0; }
        if (conn != null) { conn.close(); conn = null; }
    }

    private void closeDevice() {
        stopPlayer();
        worker.execute(this::closeNative);
    }

    void applyGain() {
        int g = gainAuto() ? -1 : Math.round(gainDb() * 10);
        worker.execute(() -> { if (dvb != 0) Native.setGain(dvb, g); });
    }

    void applyBias() {
        boolean b = bias();
        worker.execute(() -> { if (dvb != 0) Native.setBias(dvb, b); });
    }

    private void resume() {
        if (channels.isEmpty()) return;
        Channel t = channels.get(0);
        String last = prefs.getString("last", "");
        if (startLast()) for (Channel c : channels) if (c.id().equals(last)) t = c;
        play(t);
    }

    // ---------------- channels ----------------
    private File file(String n) { return new File(ctx.getFilesDir(), n); }

    private void loadChannels() {
        try {
            JSONArray a = new JSONArray(new String(Files.readAllBytes(file("channels.json").toPath()), StandardCharsets.UTF_8));
            for (int i = 0; i < a.length(); i++) channels.add(Channel.fromJson(a.getJSONObject(i)));
        } catch (Exception ignored) { }
    }

    void saveChannels() {
        try {
            JSONArray a = new JSONArray();
            for (Channel c : channels) a.put(c.toJson());
            try (FileOutputStream o = new FileOutputStream(file("channels.json"))) { o.write(a.toString().getBytes(StandardCharsets.UTF_8)); }
        } catch (Exception ignored) { }
    }

    Channel current() {
        for (Channel c : channels) if (c.id().equals(currentId)) return c;
        if (previewChannel != null && previewChannel.id().equals(currentId)) return previewChannel;
        return null;
    }

    int number(Channel ch) {
        for (int i = 0; i < channels.size(); i++) if (channels.get(i).id().equals(ch.id())) return i + 1;
        return 0;
    }

    void delete(Channel c) { channels.remove(c); saveChannels(); if (c.id().equals(currentId)) stopPlayback(); changed(); }
    void rename(Channel c, String n) { if (!n.isEmpty()) { c.name = n; saveChannels(); changed(); } }
    void toggleFavorite(Channel c) { c.favorite = !c.favorite; saveChannels(); changed(); }
    void move(Channel c, int d) {
        int i = channels.indexOf(c), j = i + d;
        if (i < 0 || j < 0 || j >= channels.size()) return;
        Collections.swap(channels, i, j);
        saveChannels();
        changed();
    }

    // ---------------- player ----------------
    void attachVideo(VLCVideoLayout v) {
        videoLayout = v;
        ensurePlayer();
        if (!mp.getVLCVout().areViewsAttached()) mp.attachViews(v, null, false, false);
    }

    void detachVideo(VLCVideoLayout v) {
        if (mp != null && videoLayout == v) { mp.detachViews(); videoLayout = null; }
    }

    private void ensurePlayer() {
        if (vlc != null) return;
        ArrayList<String> opts = new ArrayList<>();
        opts.add("--audio-time-stretch");
        opts.add("--no-stats");
        if (deinterlace()) { opts.add("--deinterlace=1"); opts.add("--deinterlace-mode=yadif2x"); }
        vlc = new LibVLC(ctx, opts);
        mp = new MediaPlayer(vlc);
        mp.setEventListener(ev -> {
            if (ev.type == MediaPlayer.Event.Playing || ev.type == MediaPlayer.Event.Vout) {
                if (playState == PlayState.TUNING) { playState = PlayState.PLAYING; changed(); }
            } else if (ev.type == MediaPlayer.Event.ESAdded || ev.type == MediaPlayer.Event.ESSelected) {
                changed();
            }
        });
    }

    private void stopPlayer() {
        if (mp != null) mp.stop();
        if (readSide != null) { try { readSide.close(); } catch (Exception ignored) { } readSide = null; }
    }

    void play(Channel ch) { play(ch, false); }

    void play(Channel ch, boolean preview) {
        if (deviceState != DeviceState.READY) return;
        if (boosting && !ch.id().equals(currentId)) Native.cancelBoost();
        if (!preview) previewChannel = null;
        currentId = ch.id();
        if (!preview) prefs.edit().putString("last", ch.id()).apply();
        playState = PlayState.TUNING;
        stopRecording();
        if (announce()) {
            String t = number(ch) > 0 ? number(ch) + ". " + ch.name : ch.name;
            EpgEvent now = nowNext(ch)[0];
            if (now != null) t += ". " + str(R.string.now) + ": " + now.title;
            say(t, false);
        }
        changed();
        int g = gen.incrementAndGet();
        ensurePlayer();
        stopPlayer();
        worker.execute(() -> {
            if (g != gen.get() || dvb == 0) return;
            Native.stopStream(dvb);
            if (ch.isWeakMux()) {
                tuneP(ch.freq, ch.bw, 4000);
                tunedFreq = ch.freq; tunedBw = ch.bw;
                List<Channel> svcs = new ArrayList<>();
                for (int k = 0; k < 6 && g == gen.get(); k++) {   // about 30 s
                    Native.waitServices(dvb, 5000);
                    svcs = services(ch.freq, ch.bw);
                    if (!svcs.isEmpty()) break;
                }
                SignalInfo sg = SignalInfo.parse(Native.signal(dvb));
                List<Channel> list = svcs;
                ui.post(() -> {
                    if (g != gen.get() || !ch.id().equals(currentId)) return;
                    int i = -1;
                    for (int k = 0; k < channels.size(); k++) if (channels.get(k).id().equals(ch.id())) i = k;
                    if (list.isEmpty()) {
                        playState = PlayState.NO_SIGNAL;
                        say(sg.has ? str(R.string.weak_mux_play, String.format(Locale.US, "%.0f", sg.cnr)) : str(R.string.no_signal), false);
                        if (i >= 0) { channels.set(i, weakMux(ch.freq, ch.bw, sg.cnr)); saveChannels(); }
                        if (sg.has && autoBoost() && !boostedFreqs.contains(ch.freq) && !autoBoostTried.contains(ch.freq)) boostSignal(true);
                        else {
                            say(str(R.string.dx_watch), false);
                            ui.postDelayed(() -> dxWatch(ch, g, sg.cnr, 0), 2000);
                        }
                    } else if (i >= 0) {
                        channels.remove(i);
                        int at = i;
                        for (Channel n : list) if (!isSaved(n)) channels.add(at++, n);
                        saveChannels();
                        say(str(R.string.services_found, list.size()), false);
                        for (Channel n : list) if (!n.scrambled) { play(n); break; }
                    }
                    changed();
                });
                return;
            }
            if (ch.scrambled) {
                if (tunedFreq != ch.freq) { tuneP(ch.freq, ch.bw, 3000); tunedFreq = ch.freq; tunedBw = ch.bw; }
                ui.post(() -> { if (ch.id().equals(currentId)) { playState = PlayState.SCRAMBLED; changed(); } });
                return;
            }
            boolean locked = true;
            if (tunedFreq != ch.freq || tunedBw != ch.bw) {
                locked = tuneP(ch.freq, ch.bw, 3000);
                tunedFreq = ch.freq;
                tunedBw = ch.bw;
            }
            if (g != gen.get()) return;
            ParcelFileDescriptor[] pipe;
            try { pipe = ParcelFileDescriptor.createPipe(); } catch (Exception e) { return; }
            Native.startStream(dvb, ch.sid, pipe[1].detachFd());
            boolean lk = locked;
            ui.post(() -> {
                if (g != gen.get()) { try { pipe[0].close(); } catch (Exception ignored) { } return; }
                readSide = pipe[0];
                Media m = new Media(vlc, pipe[0].getFileDescriptor());
                m.addOption(":demux=ts");
                m.addOption(":file-caching=600");
                m.addOption(":ts-trust-pcr");
                String al = audioLang();
                if (!al.isEmpty()) m.addOption(":audio-language=" + al);
                mp.setMedia(m);
                m.release();
                mp.play();
                if (!lk) playState = PlayState.NO_SIGNAL;
                changed();
            });
        });
    }

    void stopPlayback() {
        gen.incrementAndGet();
        currentId = null;
        playState = PlayState.IDLE;
        stopRecording();
        stopPlayer();
        worker.execute(() -> { if (dvb != 0) Native.stopStream(dvb); });
        changed();
    }

    void next() { step(1); }
    void previous() { step(-1); }
    private void step(int d) {
        if (channels.isEmpty()) return;
        int i = -1;
        for (int k = 0; k < channels.size(); k++) if (channels.get(k).id().equals(currentId)) i = k;
        int j = i + d;
        if (j >= channels.size()) j = 0;
        if (j < 0) j = channels.size() - 1;
        play(channels.get(j));
    }

    MediaPlayer.TrackDescription[] audioTracks() { return mp != null ? mp.getAudioTracks() : null; }
    MediaPlayer.TrackDescription[] spuTracks() { return mp != null ? mp.getSpuTracks() : null; }
    int audioTrack() { return mp != null ? mp.getAudioTrack() : -1; }
    int spuTrack() { return mp != null ? mp.getSpuTrack() : -1; }
    void setAudioTrack(int id) { if (mp != null) mp.setAudioTrack(id); }
    void setSpuTrack(int id) { if (mp != null) mp.setSpuTrack(id); }

    // ---------------- recording ----------------
    void toggleRecording() {
        if (recordingPath != null) { stopRecording(); return; }
        Channel ch = current();
        if (ch == null) return;
        String title = ch.name;
        EpgEvent now = nowNext(ch)[0];
        if (now != null) title += " - " + now.title;
        beginRecording(title);
    }

    private void beginRecording(String title) {
        File dir = ctx.getExternalFilesDir(Environment.DIRECTORY_MOVIES);
        if (dir == null) return;
        dir.mkdirs();
        title = title.replaceAll("[\\\\/:*?\"<>|]", "-");
        String path = new File(dir, title + " " + new SimpleDateFormat("yyyy-MM-dd HH.mm", Locale.US).format(new Date()) + ".ts").getAbsolutePath();
        worker.execute(() -> {
            boolean ok = dvb != 0 && Native.recordStart(dvb, path);
            ui.post(() -> { if (ok) { recordingPath = path; say(str(R.string.recording_to, path), false); changed(); } });
        });
    }

    void stopRecording() {
        if (recordingPath == null) return;
        recordingPath = null;
        activeScheduledId = null;
        worker.execute(() -> { if (dvb != 0) Native.recordStop(dvb); });
        changed();
    }

    // ---------------- scheduled recordings (TV guide timer) ----------------
    static final class Scheduled {
        String channelId, epgKey, title;
        int eventId;
        long start, end; // unix seconds
        String id() { return channelId + "-" + eventId + "-" + start; }
        boolean isDue(long now) { return start <= now && now < end; }
        boolean isPast(long now) { return end < now; }
    }
    final List<Scheduled> scheduled = new ArrayList<>();
    private String activeScheduledId;

    boolean isScheduled(EpgEvent ev, Channel ch) {
        for (Scheduled s : scheduled) if (s.channelId.equals(ch.id()) && s.eventId == ev.eventId && s.start == ev.start) return true;
        return false;
    }

    void scheduleRecording(EpgEvent ev, Channel ch) {
        if (isScheduled(ev, ch)) return;
        Scheduled s = new Scheduled();
        s.channelId = ch.id(); s.epgKey = ch.epgKey(); s.eventId = ev.eventId; s.title = ch.name + " - " + ev.title;
        s.start = ev.start; s.end = ev.end();
        scheduled.add(s);
        java.util.Collections.sort(scheduled, (a, b2) -> Long.compare(a.start, b2.start));
        saveScheduled();
        say(str(R.string.scheduled_fmt, ev.title), false);
        changed();
    }

    void cancelScheduled(EpgEvent ev, Channel ch) {
        for (java.util.Iterator<Scheduled> it = scheduled.iterator(); it.hasNext(); ) {
            Scheduled s = it.next();
            if (s.channelId.equals(ch.id()) && s.eventId == ev.eventId && s.start == ev.start) {
                if (s.id().equals(activeScheduledId)) stopRecording();
                it.remove();
            }
        }
        saveScheduled();
        say(str(R.string.recording_cancelled), false);
        changed();
    }

    private void loadScheduled() {
        scheduled.clear();
        try {
            JSONArray a = new JSONArray(new String(Files.readAllBytes(file("scheduled.json").toPath()), StandardCharsets.UTF_8));
            long now = System.currentTimeMillis() / 1000;
            for (int i = 0; i < a.length(); i++) {
                org.json.JSONObject o = a.getJSONObject(i);
                Scheduled s = new Scheduled();
                s.channelId = o.optString("c"); s.epgKey = o.optString("k"); s.title = o.optString("t");
                s.eventId = o.optInt("e"); s.start = o.optLong("s"); s.end = o.optLong("x");
                if (!s.isPast(now)) scheduled.add(s);
            }
        } catch (Exception ignored) { }
    }

    private void saveScheduled() {
        try {
            JSONArray a = new JSONArray();
            for (Scheduled s : scheduled)
                a.put(new org.json.JSONObject().put("c", s.channelId).put("k", s.epgKey).put("t", s.title)
                    .put("e", s.eventId).put("s", s.start).put("x", s.end));
            try (FileOutputStream o = new FileOutputStream(file("scheduled.json"))) { o.write(a.toString().getBytes(StandardCharsets.UTF_8)); }
        } catch (Exception ignored) { }
    }

    /** called every few seconds: start / stop scheduled recordings on time */
    private void checkScheduled() {
        long now = System.currentTimeMillis() / 1000;
        boolean dirty = false;
        for (java.util.Iterator<Scheduled> it = scheduled.iterator(); it.hasNext(); ) {
            Scheduled s = it.next();
            if (s.isPast(now) && !s.id().equals(activeScheduledId)) { it.remove(); dirty = true; }
        }
        if (dirty) saveScheduled();
        if (activeScheduledId != null) {
            Scheduled rec = null;
            for (Scheduled s : scheduled) if (s.id().equals(activeScheduledId)) rec = s;
            if (rec == null || !rec.isDue(now)) {
                String aid = activeScheduledId;
                stopRecording();
                say(str(R.string.scheduled_finished), false);
                for (java.util.Iterator<Scheduled> it = scheduled.iterator(); it.hasNext(); ) if (it.next().id().equals(aid)) it.remove();
                saveScheduled();
                changed();
            }
            return;
        }
        if (recordingPath != null || deviceState != DeviceState.READY || scanning || boosting || calibrating) return;
        Scheduled due = null;
        for (Scheduled s : scheduled) if (s.isDue(now)) { due = s; break; }
        if (due == null) return;
        Channel ch = null;
        for (Channel c : channels) if (c.id().equals(due.channelId)) ch = c;
        if (ch == null) return;
        final Scheduled d = due;
        activeScheduledId = d.id();
        if (!ch.id().equals(currentId)) play(ch);
        ui.postDelayed(() -> { if (d.id().equals(activeScheduledId) && recordingPath == null) beginRecording(d.title); }, 3000);
    }

    // ---------------- frequency (crystal) correction ----------------
    volatile boolean calibrating;
    int calibrateProgress;
    int ppm() { return prefs.getInt("ppm", 0); }

    void setPpm(int v) {
        int p = Math.max(-200, Math.min(200, v));
        prefs.edit().putInt("ppm", p).apply();
        worker.execute(() -> { if (dvb != 0) Native.setPpm(dvb, p); });
        changed();
    }

    /** measure the dongle's crystal error on the current (strong) multiplex and apply it (~30 s) */
    void calibratePpm() {
        Channel cur = current();
        if (deviceState != DeviceState.READY || calibrating || boosting || scanning || cur == null) return;
        int freq = cur.freq, bw = cur.bw;
        calibrating = true;
        calibrateProgress = 0;
        changed();
        say(str(R.string.calibrate_start), false);
        stopPlayer();
        worker.execute(() -> {
            if (dvb == 0) { ui.post(() -> { calibrating = false; changed(); }); return; }
            Native.stopStream(dvb);
            tunedFreq = 0;
            int[] out = new int[1];
            int r = Native.calibratePpm(dvb, freq, bw, out, pct -> ui.post(() -> { calibrateProgress = pct; changed(); }));
            ui.post(() -> {
                boolean wasCancelled = cancelCalibrateFlag;
                cancelCalibrateFlag = false;
                calibrating = false;
                if (r == 1) {
                    prefs.edit().putInt("ppm", out[0]).apply();
                    say(str(R.string.calibrate_done, out[0]), false);
                } else if (!wasCancelled) say(str(R.string.calibrate_failed), false);
                if (cur.id().equals(currentId)) play(cur);
                changed();
            });
        });
    }

    private volatile boolean cancelCalibrateFlag;
    void cancelCalibrate() { cancelCalibrateFlag = true; Native.cancelBoost(); }

    // ---------------- signal / announcements ----------------
    private void poll() {
        ui.postDelayed(this::poll, 1000);
        if (dvb == 0 || deviceState != DeviceState.READY || boosting) return;
        worker.execute(() -> {
            long h = dvb;
            if (h == 0) return;
            if (!Native.alive(h)) { ui.post(() -> { deviceState = DeviceState.LOST; changed(); }); return; }
            SignalInfo s = SignalInfo.parse(Native.signal(h));
            measureEnergyIfNoSignal(h, s);
            if (!s.locked && playState != PlayState.IDLE && currentId != null) {
                if (++unlockedPolls % 10 == 9) Native.restartAcquisition(h);
            } else unlockedPolls = 0;
            ui.post(() -> { signal = s; checkAutoBoost(s); changed(); });
        });
    }

    String signalText() {
        SignalInfo s = signal;
        if (!s.has) {
            String e = energyText();
            return e == null ? str(R.string.no_signal) : str(R.string.no_signal_energy, e);
        }
        String v = s.locked && s.errorPercent() == 0 ? str(R.string.good) : s.locked && s.errorPercent() < 20 ? str(R.string.almost) : str(R.string.too_weak);
        return str(R.string.signal_summary, String.format(Locale.US, "%.0f", s.cnr), s.errorPercent(), v);
    }

    private void speakTick() {
        ui.postDelayed(this::speakTick, 2500);
        if (speakSignal) say(signalText(), true);
    }

    void say(String text, boolean forceSpeech) {
        if (announcer != null) announcer.announce(text);
        if (forceSpeech) {
            if (tts == null) tts = new TextToSpeech(ctx, st -> { });
            tts.speak(text, TextToSpeech.QUEUE_FLUSH, null, "rtltv");
        }
    }

    // ---------------- EPG ----------------
    EpgEvent[] nowNext(Channel ch) {
        List<EpgEvent> l = epg.get(ch.epgKey());
        EpgEvent[] r = new EpgEvent[2];
        if (l == null) return r;
        long now = System.currentTimeMillis() / 1000;
        for (int i = 0; i < l.size(); i++) {
            if (l.get(i).isOn(now)) { r[0] = l.get(i); if (i + 1 < l.size()) r[1] = l.get(i + 1); return r; }
            if (l.get(i).start > now) { r[1] = l.get(i); return r; }
        }
        return r;
    }

    List<EpgEvent> eventsFor(Channel ch, long dayStartMs) {
        List<EpgEvent> out = new ArrayList<>();
        List<EpgEvent> l = epg.get(ch.epgKey());
        if (l == null) return out;
        long a = dayStartMs / 1000, b = a + 86400;
        for (EpgEvent e : l) if (e.end() > a && e.start < b) out.add(e);
        return out;
    }

    private void pollEpg() {
        ui.postDelayed(this::pollEpg, 4000);
        checkScheduled();
        if (dvb == 0) return;
        worker.execute(() -> {
            long h = dvb;
            if (h == 0) return;
            int v = Native.epgVersion(h);
            if (v == epgVersion) return;
            epgVersion = v;
            String json = Native.epg(h);
            Map<String, List<EpgEvent>> fresh = new HashMap<>();
            try {
                JSONArray a = new JSONArray(json);
                for (int i = 0; i < a.length(); i++) {
                    EpgEvent e = EpgEvent.fromJson(a.getJSONObject(i));
                    fresh.computeIfAbsent(e.key, k -> new ArrayList<>()).add(e);
                }
            } catch (Exception ignored) { }
            ui.post(() -> mergeEpg(fresh));
        });
    }

    private void mergeEpg(Map<String, List<EpgEvent>> fresh) {
        long cutoff = System.currentTimeMillis() / 1000 - 6 * 3600;
        for (Map.Entry<String, List<EpgEvent>> en : fresh.entrySet()) {
            List<EpgEvent> list = en.getValue();
            list.sort((x, y) -> Long.compare(x.start, y.start));
            long first = list.get(0).start, last = list.get(list.size() - 1).end();
            Map<Long, EpgEvent> by = new LinkedHashMap<>();
            List<EpgEvent> old = epg.get(en.getKey());
            if (old != null) for (EpgEvent e : old) if (e.end() > cutoff && (e.end() <= first || e.start >= last)) by.put(e.start, e);
            for (EpgEvent e : list) by.put(e.start, e);
            List<EpgEvent> merged = new ArrayList<>(by.values());
            merged.sort((x, y) -> Long.compare(x.start, y.start));
            epg.put(en.getKey(), merged);
        }
        saveEpg();
        changed();
    }

    private void loadEpg() {
        try {
            JSONArray a = new JSONArray(new String(Files.readAllBytes(file("epg.json").toPath()), StandardCharsets.UTF_8));
            long cutoff = System.currentTimeMillis() / 1000 - 6 * 3600;
            for (int i = 0; i < a.length(); i++) {
                EpgEvent e = EpgEvent.fromJson(a.getJSONObject(i));
                if (e.end() > cutoff) epg.computeIfAbsent(e.key, k -> new ArrayList<>()).add(e);
            }
        } catch (Exception ignored) { }
    }

    private void saveEpg() {
        JSONArray a = new JSONArray();
        try { for (List<EpgEvent> l : epg.values()) for (EpgEvent e : l) a.put(e.toJson()); } catch (Exception ignored) { }
        String s = a.toString();
        worker.execute(() -> {
            try (FileOutputStream o = new FileOutputStream(file("epg.json"))) { o.write(s.getBytes(StandardCharsets.UTF_8)); } catch (Exception ignored) { }
        });
    }

    void grabEpg() {
        if (deviceState != DeviceState.READY || epgGrabbing || scanning) return;
        List<int[]> muxes = new ArrayList<>();
        Set<Integer> seen = new HashSet<>();
        for (Channel c : channels) if (seen.add(c.freq)) muxes.add(new int[]{c.freq, c.bw});
        if (muxes.isEmpty()) return;
        Channel resume = current();
        epgGrabbing = true;
        cancel = false;
        stopPlayback();
        worker.execute(() -> {
            for (int i = 0; i < muxes.size() && !cancel; i++) {
                int k = i;
                ui.post(() -> { epgProgress = str(R.string.updating_guide, k + 1, muxes.size()); changed(); });
                if (!tuneP(muxes.get(i)[0], muxes.get(i)[1], 3000)) continue;
                int last = Native.epgSections(dvb), lastV = Native.epgVersion(dvb);
                double stable = 0, total = 0;
                while (total < 40 && stable < 5 && !cancel) {
                    try { Thread.sleep(500); } catch (InterruptedException ignored) { }
                    total += 0.5;
                    int now = Native.epgSections(dvb), v = Native.epgVersion(dvb);
                    stable = (now == last && v == lastV) ? stable + 0.5 : 0;
                    last = now; lastV = v;
                }
            }
            tunedFreq = 0;
            ui.post(() -> {
                epgGrabbing = false;
                epgProgress = "";
                pollEpg();
                if (resume != null) play(resume);
                changed();
            });
        });
    }

    void cancelLongTask() { cancel = true; }

    // ---------------- scanning ----------------
    static List<int[]> plan(String region, boolean vhf, boolean uhf) {
        List<int[]> o = new ArrayList<>();
        if ("au".equals(region)) {
            if (vhf) for (int ch = 6; ch <= 12; ch++) o.add(new int[]{177_500_000 + (ch - 6) * 7_000_000, 7_000_000, ch});
            if (uhf) for (int ch = 28; ch <= 51; ch++) o.add(new int[]{529_500_000 + (ch - 28) * 7_000_000, 7_000_000, ch});
        } else {
            if (vhf) for (int ch = 5; ch <= 12; ch++) o.add(new int[]{177_500_000 + (ch - 5) * 7_000_000, 7_000_000, ch});
            if (uhf) for (int ch = 21; ch <= 69; ch++) o.add(new int[]{474_000_000 + (ch - 21) * 8_000_000, 8_000_000, ch});
        }
        return o;
    }

    String place(int[] st) {
        String mhz = String.format(Locale.US, "%.1f MHz", st[0] / 1e6);
        return st[2] > 0 ? str(R.string.channel_n, String.valueOf(st[2])) + ", " + mhz : mhz;
    }

    private List<Channel> services(int freq, int bw) {
        List<Channel> o = new ArrayList<>();
        Set<Integer> tv = Set.of(0x01, 0x11, 0x16, 0x19, 0x1f, 0x02, 0x0a);
        try {
            JSONArray a = new JSONArray(Native.services(dvb));
            for (int i = 0; i < a.length(); i++) {
                JSONObject s = a.getJSONObject(i);
                int type = s.optInt("type");
                boolean v = s.optInt("v") != 0, au = s.optInt("a") != 0;
                if (type != 0 && !tv.contains(type)) continue;
                if (type == 0 && !v && !au) continue;
                Channel c = new Channel();
                c.freq = freq; c.bw = bw; c.sid = s.optInt("sid"); c.onid = s.optInt("onid"); c.tsid = s.optInt("tsid");
                c.type = type; c.lcn = s.optInt("lcn"); c.scrambled = s.optInt("scr") != 0; c.hasVideo = v; c.hasAudio = au;
                c.name = s.optString("name");
                if (c.name.isEmpty()) c.name = "Programa " + c.sid;
                c.provider = s.optString("prov");
                o.add(c);
            }
        } catch (Exception ignored) { }
        return o;
    }

    void autoScan(List<int[]> plan, boolean keepOthers) {
        if (deviceState != DeviceState.READY || scanning) return;
        scanning = true;
        scanProgress = 0;
        scanMax = plan.size();
        scanLog.clear();
        String previous = currentId;
        stopPlayback();
        cancel = false;
        worker.execute(() -> {
            List<Channel> found = new ArrayList<>();
            Set<Integer> scanned = new HashSet<>();
            for (int i = 0; i < plan.size() && !cancel; i++) {
                int[] st = plan.get(i);
                int k = i;
                ui.post(() -> { scanProgress = k; changed(); });
                scanned.add(st[0]);
                boolean locked = tuneP(st[0], st[1], 2000);
                List<Channel> svcs = new ArrayList<>();
                if (locked) { Native.waitServices(dvb, 20000); svcs = services(st[0], st[1]); }
                SignalInfo s = SignalInfo.parse(Native.signal(dvb));
                String line = null;
                if (!svcs.isEmpty()) {
                    found.addAll(svcs);
                    StringBuilder b = new StringBuilder(place(st)).append(": ");
                    for (int j = 0; j < svcs.size(); j++) b.append(j > 0 ? ", " : "").append(svcs.get(j).name);
                    line = b.toString();
                } else if (s.has) {
                    line = str(R.string.weak_mux, place(st), String.format(Locale.US, "%.0f", s.cnr));
                    found.add(weakMux(st[0], st[1], s.cnr));
                }
                if (line != null) { String l = line; ui.post(() -> { scanLog.add(l); say(l, false); changed(); }); }
            }
            boolean cancelled = cancel;
            tunedFreq = 0;
            List<String> netLines = new ArrayList<>();
            List<Channel> netCh = networkChannels(found, netLines);
            if (!netCh.isEmpty()) {
                Set<Integer> wf = new HashSet<>();
                for (Channel n : netCh) wf.add(n.freq);
                found.removeIf(x -> x.isWeakMux() && wf.contains(x.freq));
                found.addAll(netCh);
            }
            ui.post(() -> {
                for (String l : netLines) { scanLog.add(l); say(l, false); }
                scanning = false;
                scanProgress = scanMax;
                finishScan(found, scanned, keepOthers || cancelled, previous);
                String msg = cancelled ? str(R.string.scan_stopped) : found.isEmpty() ? str(R.string.nothing) : str(R.string.scan_done, found.size());
                scanLog.add(msg);
                say(msg, false);
                changed();
            });
        });
    }

    /** channels of weak / missing multiplexes announced by the strong ones (NIT frequency + SDT other names); worker thread */
    private List<Channel> networkChannels(List<Channel> found, List<String> lines) {
        List<Channel> out = new ArrayList<>();
        java.util.TreeMap<Integer, List<JSONObject>> byFreq = new java.util.TreeMap<>();
        try {
            JSONArray a = new JSONArray(Native.network(dvb));
            for (int i = 0; i < a.length(); i++) {
                JSONObject o = a.getJSONObject(i);
                int f = o.optInt("freq");
                if (f > 0) byFreq.computeIfAbsent(f, k -> new ArrayList<>()).add(o);
            }
        } catch (Exception ignored) { return out; }
        for (java.util.Map.Entry<Integer, List<JSONObject>> e : byFreq.entrySet()) {
            int nf = e.getKey();
            boolean received = false;
            int freq = nf;
            for (Channel c : found) {
                if (Math.abs(c.freq - nf) > 250_000) continue;
                if (c.isWeakMux()) freq = c.freq; else received = true;
            }
            if (received) continue;
            StringBuilder names = new StringBuilder();
            for (JSONObject o : e.getValue()) {
                Channel c = new Channel();
                c.freq = freq; c.bw = o.optInt("bw") > 0 ? o.optInt("bw") : 8_000_000; c.sid = o.optInt("sid");
                c.onid = o.optInt("onid"); c.tsid = o.optInt("tsid"); c.lcn = o.optInt("lcn", -1); c.type = o.optInt("type");
                c.scrambled = o.optInt("scrambled") != 0; c.name = o.optString("name"); c.provider = o.optString("provider");
                c.hasVideo = c.type != 0x02 && c.type != 0x0a; c.hasAudio = true;
                if (c.sid == 0) continue;
                boolean dup = false;
                for (Channel x : out) if (x.id().equals(c.id())) dup = true;
                if (dup) continue;
                out.add(c);
                names.append(names.length() > 0 ? ", " : "").append(c.name);
            }
            if (names.length() > 0) lines.add(str(R.string.net_channels, String.format(Locale.US, "%.1f", freq / 1e6), names.toString()));
        }
        return out;
    }

    /** DX watch: one step on the worker; re-schedules itself while the weak multiplex stays selected */
    private void dxWatch(Channel ch, int g, double lastCnr, int n) {
        worker.execute(() -> {
            if (g != gen.get() || dvb == 0 || boosting || !ch.id().equals(currentId)) return;
            Native.waitServices(dvb, 1500);
            List<Channel> list = services(ch.freq, ch.bw);
            SignalInfo s = SignalInfo.parse(Native.signal(dvb));
            if (!s.locked && n % 8 == 7) Native.restartAcquisition(dvb);
            double spoken = lastCnr;
            if (list.isEmpty() && n % 5 == 4 && s.has && Math.abs(s.cnr - lastCnr) >= 1) {
                spoken = s.cnr;
                String t = str(R.string.quality_now, String.format(Locale.US, "%.0f", s.cnr));
                ui.post(() -> { if (ch.id().equals(currentId)) say(t, false); });
            }
            double sp = spoken;
            ui.post(() -> {
                if (g != gen.get() || !ch.id().equals(currentId)) return;
                signal = s;
                if (!list.isEmpty()) {
                    int i = -1;
                    for (int k = 0; k < channels.size(); k++) if (channels.get(k).id().equals(ch.id())) i = k;
                    if (i >= 0) {
                        channels.remove(i);
                        int at = i;
                        for (Channel x : list) if (!isSaved(x)) channels.add(at++, x);
                        saveChannels();
                    }
                    say(str(R.string.services_found, list.size()), false);
                    for (Channel x : list) if (!x.scrambled) { play(x); break; }
                    changed();
                    return;
                }
                changed();
                ui.postDelayed(() -> dxWatch(ch, g, sp, n + 1), 500);
            });
        });
    }

    private void finishScan(List<Channel> found, Set<Integer> scanned, boolean keepOthers, String previous) {
        Set<String> favs = new HashSet<>();
        for (Channel c : channels) if (c.favorite) favs.add(c.id());
        List<Channel> result = new ArrayList<>();
        if (keepOthers) for (Channel c : channels) if (!scanned.contains(c.freq)) result.add(c);
        List<Channel> sorted = new ArrayList<>(found);
        sorted.sort((a, b) -> {
            if (a.isWeakMux() != b.isWeakMux()) return a.isWeakMux() ? 1 : -1;
            int la = a.lcn > 0 ? a.lcn : Integer.MAX_VALUE, lb = b.lcn > 0 ? b.lcn : Integer.MAX_VALUE;
            if (la != lb) return Integer.compare(la, lb);
            return Boolean.compare(a.isRadio(), b.isRadio());
        });
        for (Channel c : sorted) {
            boolean dup = false;
            for (Channel r : result) if (r.id().equals(c.id())) dup = true;
            if (dup) continue;
            if (favs.contains(c.id())) c.favorite = true;
            result.add(c);
        }
        if (!keepOthers || !found.isEmpty() || channels.isEmpty()) {
            channels.clear();
            channels.addAll(result);
            saveChannels();
        }
        Channel p = null;
        for (Channel c : channels) if (c.id().equals(previous)) p = c;
        if (p != null) play(p); else if (!channels.isEmpty()) play(channels.get(0));
    }

    // ---------------- radio-style manual tuner ----------------
    void setTunerPlan(List<int[]> plan) {
        int cur = tunerIndex >= 0 && tunerIndex < tunerPlan.size() ? tunerPlan.get(tunerIndex)[0] : 0;
        tunerPlan.clear();
        tunerPlan.addAll(plan);
        tunerIndex = 0;
        for (int i = 0; i < plan.size(); i++) if (plan.get(i)[0] == cur) tunerIndex = i;
        changed();
    }

    void tunerStep(int dir) {
        if (tunerPlan.isEmpty()) return;
        int n = tunerPlan.size();
        tunerGo(((tunerIndex + dir) % n + n) % n);
    }

    void tunerGo(int index) {
        if (deviceState != DeviceState.READY || tunerPlan.isEmpty() || scanning) return;
        tunerIndex = Math.max(0, Math.min(index, tunerPlan.size() - 1));
        tunerTune(tunerPlan.get(tunerIndex), 2500);
    }

    void tunerExact(double mhz, int bwMhz) {
        if (deviceState != DeviceState.READY || scanning) return;
        tunerTune(new int[]{(int) Math.round(mhz * 1e6), bwMhz * 1_000_000, 0}, 3000);
    }

    private void tunerTune(int[] st, int timeout) {
        int g = gen.incrementAndGet();
        tunerSeeking = false;
        tunerBegin();
        worker.execute(() -> {
            if (g != gen.get() || dvb == 0) return;
            boolean locked = tuneP(st[0], st[1], timeout);
            tunedFreq = st[0]; tunedBw = st[1];
            tunerProbe(st, locked, g);
        });
    }

    void tunerSeek(int dir) {
        if (deviceState != DeviceState.READY || tunerPlan.isEmpty() || scanning) return;
        int g = gen.incrementAndGet();
        List<int[]> plan = new ArrayList<>(tunerPlan);
        int start = tunerIndex;
        tunerSeeking = true;
        tunerBegin();
        worker.execute(() -> {
            int i = start, n = plan.size();
            for (int k = 0; k < n; k++) {
                if (g != gen.get() || dvb == 0) return;
                i = ((i + dir) % n + n) % n;
                int idx = i;
                ui.post(() -> { if (g == gen.get()) { tunerIndex = idx; changed(); } });
                int[] st = plan.get(i);
                boolean locked = tuneP(st[0], st[1], 1500);
                tunedFreq = st[0]; tunedBw = st[1];
                SignalInfo s = SignalInfo.parse(Native.signal(dvb));
                if (locked || s.has) { tunerProbe(st, locked, g); return; }
            }
            ui.post(() -> {
                if (g != gen.get()) return;
                tunerSeeking = false;
                manualMessage = str(R.string.nothing);
                say(manualMessage, tunerSpeak);
                changed();
            });
        });
    }

    void tunerStop() { gen.incrementAndGet(); tunerSeeking = false; }

    private void tunerBegin() {
        stopRecording();
        manualServices.clear();
        manualMessage = str(R.string.tuning);
        if (currentId != null) {
            currentId = null;
            playState = PlayState.IDLE;
            stopPlayer();
        }
        previewChannel = null;
        changed();
    }

    private void tunerProbe(int[] st, boolean locked, int g) {
        List<Channel> list = new ArrayList<>();
        if (locked) { Native.waitServices(dvb, 15000); list = services(st[0], st[1]); }
        SignalInfo s = SignalInfo.parse(Native.signal(dvb));
        List<Channel> l = list;
        ui.post(() -> {
            if (g != gen.get()) return;
            tunerSeeking = false;
            manualServices.clear();
            manualServices.addAll(l);
            String msg;
            if (!l.isEmpty()) {
                StringBuilder b = new StringBuilder(place(st)).append(": ");
                for (int j = 0; j < l.size(); j++) b.append(j > 0 ? ", " : "").append(l.get(j).name);
                msg = b + ". " + str(R.string.services_found, l.size());
            } else if (s.has) msg = str(R.string.weak_mux, place(st), String.format(Locale.US, "%.0f", s.cnr));
            else msg = place(st) + ": " + str(R.string.no_signal);
            manualMessage = msg;
            say(msg, tunerSpeak);
            for (Channel c : l) if (!c.scrambled && !c.isRadio()) { preview(c); break; }
            changed();
        });
    }

    Channel weakMux(int freq, int bw, double cnr) {
        Channel c = new Channel();
        c.freq = freq; c.bw = bw; c.sid = 0; c.type = -1;
        c.name = str(R.string.weak_mux_name, String.format(Locale.US, "%.1f", freq / 1e6), String.format(Locale.US, "%.0f", cnr));
        return c;
    }

    void preview(Channel c) { previewChannel = c; play(c, true); }
    boolean isSaved(Channel c) { for (Channel x : channels) if (x.id().equals(c.id())) return true; return false; }
    void saveChannel(Channel c) {
        if (!isSaved(c)) { channels.add(c); saveChannels(); }
        if (previewChannel != null && previewChannel.id().equals(c.id())) { previewChannel = null; prefs.edit().putString("last", c.id()).apply(); }
        changed();
    }

    // ---------------- device report ----------------
    interface ReportCallback { void done(String text); }

    void deviceReport(ReportCallback cb) {
        UsbManager m = (UsbManager) ctx.getSystemService(Context.USB_SERVICE);
        StringBuilder sb = new StringBuilder();
        sb.append("RTL TV Android ").append(BuildConfigShim.version(ctx)).append(", Android ").append(Build.VERSION.RELEASE)
          .append(" (API ").append(Build.VERSION.SDK_INT).append("), ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append('\n');
        sb.append("\n== USB devices ==\n");
        for (UsbDevice d : m.getDeviceList().values()) {
            sb.append(String.format(Locale.US, "%04x:%04x %s class %02x \"%s\" \"%s\"%s\n", d.getVendorId(), d.getProductId(), d.getDeviceName(),
                d.getDeviceClass(), d.getManufacturerName(), d.getProductName(), KnownDevices.isKnown(d.getVendorId(), d.getProductId()) ? " [RTL2832]" : ""));
            for (int i = 0; i < d.getInterfaceCount(); i++) {
                android.hardware.usb.UsbInterface itf = d.getInterface(i);
                sb.append(String.format(Locale.US, "    if %d class %02x/%02x/%02x eps:", itf.getId(), itf.getInterfaceClass(), itf.getInterfaceSubclass(), itf.getInterfaceProtocol()));
                for (int e = 0; e < itf.getEndpointCount(); e++)
                    sb.append(String.format(Locale.US, " %02x/%d/%d", itf.getEndpoint(e).getAddress(), itf.getEndpoint(e).getType(), itf.getEndpoint(e).getMaxPacketSize()));
                sb.append('\n');
            }
        }
        UsbDevice d = findDevice();
        if (d == null || !m.hasPermission(d)) {
            String t = sb.toString();
            ui.post(() -> cb.done(t));
            return;
        }
        boolean wasOpen = deviceState == DeviceState.READY;
        stopPlayback();
        worker.execute(() -> {
            closeNative();
            UsbDeviceConnection c = m.openDevice(d);
            if (c != null) { sb.append('\n').append(Native.report(c.getFileDescriptor())); c.close(); }
            String t = sb.toString();
            ui.post(() -> {
                deviceState = DeviceState.NONE;
                cb.done(t);
                if (wasOpen || true) connect();
            });
        });
    }
}

/** Small helper to read the app version without generated BuildConfig. */
final class BuildConfigShim {
    static String version(Context c) {
        try { return c.getPackageManager().getPackageInfo(c.getPackageName(), 0).versionName; } catch (Exception e) { return "?"; }
    }
}
