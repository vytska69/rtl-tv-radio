package lt.rtlradio;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;

import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * RTL Radio main screen, laid out like the Mac app: Now playing, Explore (everything the app can do,
 * as activities), Library (memories and scan results) and Events (live decoder output).
 * Built for TalkBack: plain buttons and lists, no text that changes under the finger; lists are
 * rebuilt only when their content changes, so focus stays where it is.
 */
public class MainActivity extends Activity implements Radio.Listener {
    private Radio r;
    private enum Tab { NOW, EXPLORE, LIBRARY, EVENTS }
    private Tab tab = Tab.NOW;
    private final Button[] tabButtons = new Button[4];
    private FrameLayout content;
    private View nowPage, explorePage, libraryPage, eventsPage;
    private TextView busyView;
    private Button busyStop;

    // now playing
    private TextView freqView, infoView;
    private EditText freqEdit;
    private Spinner unitSpin, modeSpin, bwSpin, stepSpin;
    private Button muteBtn, recBtn, stopDecBtn;
    private LinearLayout analogControls;

    // library
    private Spinner filterSpin;
    private Button libScanBtn;
    private EditText libSearch;
    private ArrayAdapter<String> libAdapter;
    private final List<Object> libRows = new ArrayList<>();
    private String libSig = "";

    // events
    private TextView evTitle, evHero, evHint;
    private LinearLayout evActions, evIdle;
    private ListView evList;
    private ArrayAdapter<String> evAdapter;
    private final List<Object> evRows = new ArrayList<>();
    private String evSig = "", evActionsSig = "";

    private String lastFreqText = "", lastInfo = "";
    private boolean updating;
    private static final int[] STEPS = {100, 500, 1000, 5000, 9000, 10000, 12500, 25000, 100000, 1000000};
    private static final String[] UNITS = {"auto", "Hz", "kHz", "MHz"};

    static int dp(Context c, int v) { return Math.round(v * c.getResources().getDisplayMetrics().density); }

    // ------------------------------------------------------------------ activities (same set as the Mac app)
    private enum Act {
        FM(R.string.act_fm, R.string.sub_fm, 0), AM(R.string.act_am, R.string.sub_am, 0), DAB(R.string.act_dab, R.string.sub_dab, 0),
        SW(R.string.act_sw, R.string.sub_sw, 0), AIR(R.string.act_air, R.string.sub_air, 0), MARINE(R.string.act_marine, R.string.sub_marine, 0),
        AMATEUR(R.string.act_amateur, R.string.sub_amateur, 0), PMR(R.string.act_pmr, R.string.sub_pmr, 0), CB(R.string.act_cb, R.string.sub_cb, 0),
        AIRCRAFT(R.string.act_aircraft, R.string.sub_aircraft, 1), SHIPS(R.string.act_ships, R.string.sub_ships, 1),
        APRS(R.string.act_aprs, R.string.sub_aprs, 1), SENSORS(R.string.act_sensors, R.string.sub_sensors, 1),
        SONDES(R.string.act_sondes, R.string.sub_sondes, 1), SATELLITE(R.string.act_satellite, R.string.sub_satellite, 1),
        FIND_FM(R.string.act_find_fm, R.string.sub_find_fm, 2), FIND_AM(R.string.act_find_am, R.string.sub_find_am, 2),
        FIND_ALL(R.string.act_find_all, R.string.sub_find_all, 2), MOBILE(R.string.act_mobile, R.string.sub_mobile, 2), SPECTRUM(R.string.act_spectrum, R.string.sub_spectrum, 2);
        final int title, sub, kind;
        Act(int t, int s, int k) { title = t; sub = s; kind = k; }
        int decoder() {
            switch (this) {
                case DAB: return Native.DAB;
                case AIRCRAFT: return Native.ADSB;
                case SHIPS: return Native.AIS;
                case APRS: return Native.APRS;
                case SENSORS: return Native.ISM;
                case SONDES: return Native.SONDE;
                case SATELLITE: return Native.LRPT;
                default: return -1;
            }
        }
    }

    private void start(Act a) {
        int d = a.decoder();
        if (d >= 0) { r.enterDecoder(d); show(Tab.EVENTS); return; }
        switch (a) {
            case FM: { Radio.Station s = firstOf(Native.WFM); r.listen(s == null ? 96_200_000L : s.freq, Native.WFM, 100_000); show(Tab.NOW); break; }
            case AM: { Radio.Station s = firstOf(Native.AM); r.listen(s == null ? 531_000L : s.freq, Native.AM, 9_000); show(Tab.NOW); break; }
            case SW: r.listen(5_900_000L, Native.AM, 5_000); show(Tab.NOW); break;
            case AIR: r.listen(118_000_000L, Native.AM, 25_000); show(Tab.NOW); break;
            case MARINE: r.listen(156_800_000L, Native.NFM, 25_000); show(Tab.NOW); break;
            case AMATEUR: r.listen(145_500_000L, Native.NFM, 12_500); show(Tab.NOW); break;
            case PMR: r.listen(446_006_250L, Native.NFM, 12_500); show(Tab.NOW); break;
            case CB: r.listen(27_065_000L, Native.NFM, 10_000); show(Tab.NOW); break;
            case FIND_FM: r.scanFM(); setFilter(2); show(Tab.LIBRARY); break;
            case FIND_AM: r.scanAM("mw"); setFilter(3); show(Tab.LIBRARY); break;
            case FIND_ALL: r.scanAll(true, true); setFilter(4); show(Tab.LIBRARY); break;
            case MOBILE: r.scanMobile(); setFilter(5); show(Tab.LIBRARY); break;
            case SPECTRUM: spectrum(); break;
            default: break;
        }
    }

    private Radio.Station firstOf(int mode) {
        for (Radio.Station s : r.stations) if (s.mode == mode) return s;
        return null;
    }

    // ------------------------------------------------------------------ layout
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        r = Radio.get();
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(this, 8);
        root.setPadding(pad, pad, pad, pad);

        LinearLayout tabs = row();
        int[] names = {R.string.tab_now, R.string.tab_explore, R.string.tab_library, R.string.tab_events};
        for (int i = 0; i < 4; i++) {
            final Tab t = Tab.values()[i];
            Button bt = btn(getString(names[i]), names[i], v -> show(t));
            tabButtons[i] = bt;
            tabs.addView(bt);
        }
        tabs.addView(btn(getString(R.string.settings), R.string.settings, v -> settings()));
        root.addView(scroll(tabs));

        LinearLayout busyRow = row();
        busyView = new TextView(this);
        busyRow.addView(busyView, new LinearLayout.LayoutParams(0, -2, 1));
        busyStop = btn(getString(R.string.stop), R.string.stop, v -> r.cancelBusy());
        busyRow.addView(busyStop);
        root.addView(busyRow);

        content = new FrameLayout(this);
        root.addView(content, new LinearLayout.LayoutParams(-1, 0, 1));

        nowPage = buildNow();
        explorePage = buildExplore();
        libraryPage = buildLibrary();
        eventsPage = buildEvents();
        for (View v : new View[]{nowPage, explorePage, libraryPage, eventsPage}) { v.setVisibility(View.GONE); content.addView(v); }

        Insets.apply(root);
        setContentView(root);
        tab = Tab.values()[Math.max(0, Math.min(3, r.prefs().getInt("tab", 0)))];
        show(tab);
        if (Build.VERSION.SDK_INT >= 33) requestPermissions(new String[]{"android.permission.POST_NOTIFICATIONS"}, 1);
    }

    private void show(Tab t) {
        tab = t;
        r.prefs().edit().putInt("tab", t.ordinal()).apply();
        View[] pages = {nowPage, explorePage, libraryPage, eventsPage};
        for (int i = 0; i < 4; i++) {
            boolean on = i == t.ordinal();
            pages[i].setVisibility(on ? View.VISIBLE : View.GONE);
            tabButtons[i].setSelected(on);
            tabButtons[i].setTypeface(null, on ? Typeface.BOLD : Typeface.NORMAL);
            if (Build.VERSION.SDK_INT >= 30) tabButtons[i].setStateDescription(on ? getString(R.string.selected_state) : "");
        }
        libSig = ""; evSig = ""; evActionsSig = "";
        onRadioChanged();
    }

    // ---- now playing
    private View buildNow() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        freqView = new TextView(this);
        freqView.setTextSize(28);
        root.addView(freqView);
        infoView = new TextView(this);
        infoView.setTextSize(16);
        root.addView(infoView);
        stopDecBtn = btn(getString(R.string.stop_decoding), R.string.stop_decoding, v -> r.leaveDecoder());
        root.addView(stopDecBtn);

        analogControls = new LinearLayout(this);
        analogControls.setOrientation(LinearLayout.VERTICAL);
        LinearLayout tuneRow = row();
        tuneRow.addView(btn("◀", R.string.step_down, v -> r.stepBy(-1)));
        tuneRow.addView(btn("▶", R.string.step_up, v -> r.stepBy(1)));
        tuneRow.addView(btn("⏪", R.string.seek_down, v -> r.seek(-1)));
        tuneRow.addView(btn("⏩", R.string.seek_up, v -> r.seek(1)));
        analogControls.addView(scroll(tuneRow));

        LinearLayout entry = row();
        freqEdit = new EditText(this);
        freqEdit.setHint(R.string.frequency);
        freqEdit.setContentDescription(getString(R.string.frequency));
        freqEdit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        freqEdit.setImeOptions(EditorInfo.IME_ACTION_GO);
        freqEdit.setOnEditorActionListener((v, a, ev) -> { tuneTyped(); return true; });
        entry.addView(freqEdit, new LinearLayout.LayoutParams(0, -2, 1));
        unitSpin = spinner(R.string.unit, new String[]{getString(R.string.unit_auto), "Hz", "kHz", "MHz"});
        unitSpin.setSelection(r.prefs().getInt("unit", 0));
        entry.addView(unitSpin);
        entry.addView(btn(getString(R.string.tune), R.string.tune, v -> tuneTyped()));
        analogControls.addView(entry);

        LinearLayout modes = row();
        modeSpin = spinner(R.string.mode, Band.MODES);
        modes.addView(modeSpin);
        bwSpin = spinner(R.string.bandwidth, new String[0]);
        modes.addView(bwSpin);
        String[] st = new String[STEPS.length];
        for (int i = 0; i < STEPS.length; i++) st[i] = getString(R.string.step) + " " + Band.formatBw(STEPS[i]);
        stepSpin = spinner(R.string.step, st);
        modes.addView(stepSpin);
        analogControls.addView(scroll(modes));
        root.addView(analogControls);

        LinearLayout vol = row();
        TextView vl = new TextView(this);
        vl.setText(R.string.volume);
        vol.addView(vl);
        SeekBar vs = new SeekBar(this);
        vs.setMax(100);
        vs.setProgress(Math.round(r.volume() * 100));
        vs.setContentDescription(getString(R.string.volume));
        vs.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar s, int p, boolean user) { if (user) r.setVolume(p / 100f); }
            @Override public void onStartTrackingTouch(SeekBar s) { }
            @Override public void onStopTrackingTouch(SeekBar s) { }
        });
        vol.addView(vs, new LinearLayout.LayoutParams(0, -2, 1));
        muteBtn = btn(getString(R.string.mute), R.string.mute, v -> r.setMuted(!r.muted));
        vol.addView(muteBtn);
        root.addView(vol);

        LinearLayout actions = row();
        actions.addView(btn(getString(R.string.status), R.string.status, v -> r.say(statusText())));
        actions.addView(btn(getString(R.string.save_memory), R.string.save_memory, v -> saveMemory()));
        recBtn = btn(getString(R.string.record), R.string.record, v -> r.toggleRecording());
        actions.addView(recBtn);
        root.addView(scroll(actions));

        modeSpin.setOnItemSelectedListener(sel(pos -> { if (r.decoder < 0 && pos != r.mode) r.setMode(pos); }));
        bwSpin.setOnItemSelectedListener(sel(pos -> {
            int[] bws = Band.BANDWIDTHS[r.mode];
            if (pos < bws.length && bws[pos] != r.bw) r.setBandwidth(bws[pos]);
        }));
        stepSpin.setOnItemSelectedListener(sel(pos -> { if (STEPS[pos] != r.step) r.setStep(STEPS[pos]); }));
        unitSpin.setOnItemSelectedListener(sel(pos -> r.prefs().edit().putInt("unit", pos).apply()));

        ScrollView sv = new ScrollView(this);
        sv.addView(root);
        return sv;
    }

    // ---- explore
    private View buildExplore() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.addView(header(getString(R.string.tab_explore), 24));
        int[] secs = {R.string.sec_listen, R.string.sec_decode, R.string.sec_discover};
        for (int k = 0; k < 3; k++) {
            root.addView(header(getString(secs[k]), 20));
            for (Act a : Act.values()) if (a.kind == k) root.addView(tile(a));
        }
        ScrollView sv = new ScrollView(this);
        sv.addView(root);
        return sv;
    }

    private Button tile(Act a) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        b.setText(getString(a.title) + "\n" + getString(a.sub));
        b.setContentDescription(getString(a.title) + ". " + getString(a.sub));
        b.setOnClickListener(v -> start(a));
        return b;
    }

    private TextView header(String t, int size) {
        TextView v = new TextView(this);
        v.setText(t);
        v.setTextSize(size);
        v.setTypeface(null, Typeface.BOLD);
        v.setPadding(0, dp(this, 12), 0, dp(this, 4));
        if (Build.VERSION.SDK_INT >= 28) v.setAccessibilityHeading(true);
        return v;
    }

    // ---- library
    private View buildLibrary() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.addView(header(getString(R.string.tab_library), 24));
        LinearLayout top = row();
        filterSpin = spinner(R.string.show, new String[]{getString(R.string.filter_all), getString(R.string.filter_fav), getString(R.string.filter_fm),
            getString(R.string.filter_am), getString(R.string.filter_found), getString(R.string.filter_mobile), getString(R.string.filter_dab)});
        filterSpin.setSelection(r.prefs().getInt("libFilter", 0));
        filterSpin.setOnItemSelectedListener(sel(pos -> { r.prefs().edit().putInt("libFilter", pos).apply(); libSig = ""; onRadioChanged(); }));
        top.addView(filterSpin);
        libScanBtn = btn("", R.string.scan_fm, v -> libScan());
        top.addView(libScanBtn);
        root.addView(scroll(top));
        libSearch = new EditText(this);
        libSearch.setHint(R.string.search_library);
        libSearch.setContentDescription(getString(R.string.search_library));
        libSearch.setSingleLine(true);
        libSearch.addTextChangedListener(new android.text.TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) { }
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) { }
            @Override public void afterTextChanged(android.text.Editable e) { libSig = ""; onRadioChanged(); }
        });
        root.addView(libSearch);
        ListView list = new ListView(this);
        libAdapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, new ArrayList<>());
        list.setAdapter(libAdapter);
        list.setOnItemClickListener((p, v, pos, id) -> libOpen(pos, false));
        list.setOnItemLongClickListener((p, v, pos, id) -> { libOpen(pos, true); return true; });
        root.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        return root;
    }

    private void setFilter(int f) { r.prefs().edit().putInt("libFilter", f).apply(); if (filterSpin != null) filterSpin.setSelection(f); libSig = ""; }

    private void libScan() {
        switch (filterSpin.getSelectedItemPosition()) {
            case 3: chooseAm(); break;
            case 4: chooseAll(); break;
            case 5: r.scanMobile(); break;
            case 6: r.scanDab(); break;
            default: r.scanFM(); break;
        }
    }

    private void libOpen(int pos, boolean menu) {
        if (pos >= libRows.size()) return;
        Object o = libRows.get(pos);
        if (o instanceof Radio.Station) {
            Radio.Station s = (Radio.Station) o;
            if (s.info) r.say(s.title());   // a mobile carrier: presence only, nothing to listen to
            else if (menu) stationMenu(s); else { r.play(s); show(Tab.NOW); }
        } else if (o instanceof Radio.DabService) {
            r.playDab((Radio.DabService) o, true);
            show(Tab.EVENTS);
        }
    }

    private void updateLibrary() {
        int f = filterSpin.getSelectedItemPosition();
        int scanText = f == 3 ? R.string.scan_am : f == 4 ? R.string.scan_all : f == 5 ? R.string.act_mobile : f == 6 ? R.string.scan_dab : R.string.scan_fm;
        libScanBtn.setText(scanText);
        libScanBtn.setContentDescription(getString(scanText));
        libScanBtn.setEnabled(!r.busy);
        String q = libSearch.getText().toString().trim().toLowerCase(Locale.ROOT);
        StringBuilder sig = new StringBuilder().append(f).append('|').append(q).append('|');
        for (Radio.Station s : r.memories) sig.append(s.freq).append(s.name).append(';');
        sig.append('|');
        for (Radio.Station s : r.stations) sig.append(s.freq).append(s.name).append(';');
        sig.append('|');
        for (Radio.DabService d : r.dabFound) sig.append(d.sid).append(d.label).append(';');
        if (sig.toString().equals(libSig)) return;
        libSig = sig.toString();
        libRows.clear();
        List<String> t = new ArrayList<>();
        if (f == 0 || f == 1) for (Radio.Station s : r.memories) { libRows.add(s); t.add("★ " + s.title() + ", " + Band.MODES[s.mode]); }
        if (f == 0 || f == 2) for (Radio.Station s : r.stations) if (isFm(s)) { libRows.add(s); t.add(s.title()); }
        if (f == 0 || f == 3) for (Radio.Station s : r.stations) if (s.mode == Native.AM && !isFm(s)) { libRows.add(s); t.add(s.title() + ", " + Band.bandName(s.freq) + ", AM"); }
        if (f == 0 || f == 4) for (Radio.Station s : r.stations) if (!isFm(s) && s.mode != Native.AM && !s.info) { libRows.add(s); t.add(s.title() + ", " + Band.bandName(s.freq) + ", " + Band.MODES[s.mode]); }
        if (f == 0 || f == 5) for (Radio.Station s : r.stations) if (s.info) { libRows.add(s); t.add(s.title()); }
        if (f == 0 || f == 6) for (Radio.DabService d : r.dabFound) { libRows.add(d); t.add(dabText(d)); }
        if (!q.isEmpty()) for (int i = t.size() - 1; i >= 0; i--) if (!t.get(i).toLowerCase(Locale.ROOT).contains(q)) { t.remove(i); libRows.remove(i); }
        if (t.isEmpty()) { libRows.add(null); t.add(getString(R.string.nothing_yet)); }
        libAdapter.clear();
        libAdapter.addAll(t);
    }

    private static boolean isFm(Radio.Station s) { return s.mode == Native.WFM && s.freq >= 87_500_000L && s.freq <= 108_000_000L; }

    private String dabText(Radio.DabService d) {
        return d.label + ", " + (d.plus ? "DAB+" : "DAB") + ", " + d.bitrate + " kbit/s, " + d.block;
    }

    // ---- events
    private View buildEvents() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        evTitle = header(getString(R.string.tab_events), 24);
        root.addView(evTitle);
        evHero = new TextView(this);
        evHero.setTextSize(26);
        evHero.setTypeface(null, Typeface.BOLD);
        root.addView(evHero);
        evHint = new TextView(this);
        root.addView(evHint);
        evActions = row();
        root.addView(scroll(evActions));

        evIdle = new LinearLayout(this);
        evIdle.setOrientation(LinearLayout.VERTICAL);
        for (Act a : Act.values()) if (a.kind == 1 || a == Act.DAB) evIdle.addView(tile(a));
        ScrollView idleScroll = new ScrollView(this);
        idleScroll.addView(evIdle);
        root.addView(idleScroll, new LinearLayout.LayoutParams(-1, 0, 1));

        evList = new ListView(this);
        evAdapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, new ArrayList<>());
        evList.setAdapter(evAdapter);
        evList.setOnItemClickListener((p, v, pos, id) -> evOpen(pos));
        root.addView(evList, new LinearLayout.LayoutParams(-1, 0, 1));
        return root;
    }

    private void evOpen(int pos) {
        if (pos >= evRows.size()) return;
        Object o = evRows.get(pos);
        if (o instanceof Radio.DabService) r.playDab((Radio.DabService) o, true);
        else if (o instanceof Radio.Picture) showPicture((Radio.Picture) o);
    }

    private void showPicture(Radio.Picture p) {
        android.graphics.Bitmap b = r.pictureBitmap(p);
        if (b == null) return;
        ImageView iv = new ImageView(this);
        iv.setImageBitmap(b);
        iv.setAdjustViewBounds(true);
        iv.setContentDescription(getString(R.string.picture_n, p.apid, p.rows / 8));
        ScrollView sv = new ScrollView(this);
        sv.addView(iv);
        new AlertDialog.Builder(this).setTitle(getString(R.string.act_satellite)).setView(sv)
            .setPositiveButton(R.string.save_pictures, (d, w) -> r.savePictures()).setNegativeButton(R.string.close, null).show();
    }

    private void updateEvents() {
        boolean running = r.decoder >= 0;
        View idle = (View) evIdle.getParent();
        idle.setVisibility(running ? View.GONE : View.VISIBLE);
        evList.setVisibility(running ? View.VISIBLE : View.GONE);
        if (!running) {
            evTitle.setText(R.string.tab_events);
            evHero.setText("");
            evHint.setText(R.string.events_idle);
            if (!evActionsSig.isEmpty()) { evActions.removeAllViews(); evActionsSig = ""; }
            return;
        }
        int d = r.decoder;
        List<Object> rows = new ArrayList<>();
        List<String> t = new ArrayList<>();
        String hero, hint;
        if (d == Native.DAB) {
            Radio.DabService cur = r.currentDab();
            hero = cur != null ? cur.label : getString(r.dabSync == 0 ? R.string.dab_searching : R.string.dab_choose);
            List<String> sub = new ArrayList<>();
            if (!r.dabEnsemble.isEmpty()) sub.add(r.dabEnsemble);
            sub.add(Radio.dabBlock(r.freq));
            if (!r.dabAudio.isEmpty()) sub.add(r.dabAudio);
            hint = android.text.TextUtils.join(" · ", sub) + (r.dabDls.isEmpty() ? "" : "\n" + r.dabDls);
            List<Radio.DabService> list = r.dabServices.isEmpty() ? r.dabFound : r.dabServices;
            for (Radio.DabService s : list) {
                rows.add(s);
                t.add((s.sid == r.dabSelected ? "▶ " : "") + dabText(s));
            }
        } else if (d == Native.ADSB) {
            hero = getString(R.string.aircraft_n, r.aircraft.size());
            hint = getString(R.string.about_adsb);
            List<Radio.Live> l = new ArrayList<>(r.aircraft.values());
            java.util.Collections.reverse(l);
            for (Radio.Live a : l) { rows.add(a); t.add(aircraftText(a)); }
        } else if (d == Native.AIS) {
            hero = getString(R.string.ships_n, r.ships.size());
            hint = getString(R.string.about_ais);
            List<Radio.Live> l = new ArrayList<>(r.ships.values());
            java.util.Collections.reverse(l);
            for (Radio.Live s : l) { rows.add(s); t.add(shipText(s)); }
        } else if (d == Native.LRPT) {
            hero = r.decoderTitle(d);
            hint = getString(R.string.about_lrpt);
            for (Radio.Picture p : r.pictures) { rows.add(p); t.add(getString(R.string.picture_n, p.apid, p.rows / 8)); }
            for (Radio.Msg m : r.messages) { rows.add(m); t.add(msgText(m)); }
        } else {
            hero = r.decoderTitle(d) + ", " + Band.format(r.freq);
            hint = getString(d == Native.SONDE ? R.string.about_sonde : d == Native.ISM ? R.string.about_ism : R.string.about_aprs);
            if (d == Native.ISM) for (Radio.Live s : r.sensors.values()) { rows.add(s); t.add(s.title + ": " + s.text); }
            for (Radio.Msg m : r.messages) { rows.add(m); t.add(msgText(m)); }
        }
        evTitle.setText(r.decoderTitle(d) + " · " + getString(R.string.live) + " · " + getString(R.string.items_n, t.size()));
        if (!hero.contentEquals(evHero.getText())) evHero.setText(hero);
        if (t.isEmpty()) hint = hint + "\n" + getString(R.string.waiting);
        if (!hint.contentEquals(evHint.getText())) evHint.setText(hint);

        String asig = d + "|" + r.busy + "|" + r.pictures.isEmpty() + "|" + (r.recordingPath != null);
        if (!asig.equals(evActionsSig)) {
            evActionsSig = asig;
            evActions.removeAllViews();
            if (d == Native.DAB) {
                evActions.addView(btn(getString(R.string.prev_programme), R.string.prev_programme, v -> r.stepDab(-1)));
                evActions.addView(btn(getString(R.string.next_programme), R.string.next_programme, v -> r.stepDab(1)));
                Button sc = btn(getString(R.string.scan_dab), R.string.scan_dab, v -> r.scanDab());
                sc.setEnabled(!r.busy);
                evActions.addView(sc);
                int rt = r.recordingPath != null ? R.string.stop_recording : R.string.record;
                evActions.addView(btn(getString(rt), rt, v -> r.toggleRecording()));
            }
            if (d == Native.LRPT && !r.pictures.isEmpty())
                evActions.addView(btn(getString(R.string.save_pictures), R.string.save_pictures, v -> r.savePictures()));
            evActions.addView(btn(getString(R.string.about_decoder), R.string.about_decoder, v -> r.say(aboutText(d))));
            evActions.addView(btn(getString(R.string.stop_decoding), R.string.stop_decoding, v -> { r.leaveDecoder(); show(Tab.NOW); }));
        }

        String sig = android.text.TextUtils.join("\n", t);
        if (sig.equals(evSig)) return;
        evSig = sig;
        evRows.clear();
        evRows.addAll(rows);
        evAdapter.clear();
        evAdapter.addAll(t);
    }

    private String aboutText(int d) {
        switch (d) {
            case Native.ADSB: return getString(R.string.about_adsb);
            case Native.AIS: return getString(R.string.about_ais);
            case Native.SONDE: return getString(R.string.about_sonde);
            case Native.ISM: return getString(R.string.about_ism);
            case Native.APRS: return getString(R.string.about_aprs);
            case Native.LRPT: return getString(R.string.about_lrpt);
            case Native.DAB: return getString(R.string.about_dab);
            default: return "";
        }
    }

    private static String aircraftText(Radio.Live a) {
        StringBuilder b = new StringBuilder(a.title.isEmpty() ? String.format(Locale.US, "ICAO %06X", a.id) : a.title);
        if (a.v1 != 0) b.append(", ").append(Math.round(a.v1)).append(" ft");
        if (a.v2 != 0) b.append(", ").append(Math.round(a.v2)).append(" kt, ").append(Math.round(a.v3)).append("°");
        if (a.pos) b.append(String.format(Locale.US, ", %.3f, %.3f", a.lat, a.lon));
        return b.toString();
    }

    private static String shipText(Radio.Live s) {
        StringBuilder b = new StringBuilder(s.title.isEmpty() ? "MMSI " + s.id : s.title);
        if (s.v1 > 0) b.append(String.format(Locale.US, ", %.1f kn", s.v1));
        if (s.v2 > 0) b.append(", ").append(Math.round(s.v2)).append("°");
        if (s.pos) b.append(String.format(Locale.US, ", %.3f, %.3f", s.lat, s.lon));
        return b.toString();
    }

    private static String msgText(Radio.Msg m) {
        String time = new SimpleDateFormat("HH:mm:ss", Locale.US).format(new Date(m.time));
        return time + "  " + (m.tag.isEmpty() ? "" : m.tag + ": ") + m.text;
    }

    // ---- spectrum analyser
    private static final double[][] SPECTRUM_RANGES = {
        {87.5e6, 108e6}, {118e6, 137e6}, {144e6, 146e6}, {156e6, 163e6}, {174e6, 240e6}, {430e6, 440e6}, {446e6, 446.2e6}, {0.5e6, 30e6}, {30e6, 1766e6}};
    private static final String[] SPECTRUM_NAMES = {"FM 87.5–108 MHz", "Air 118–137 MHz", "2 m 144–146 MHz", "Marine 156–163 MHz",
        "DAB 174–240 MHz", "70 cm 430–440 MHz", "PMR446", "HF 0.5–30 MHz", "VHF/UHF 30–1766 MHz"};

    private void spectrum() {
        new AlertDialog.Builder(this).setTitle(R.string.spectrum_range).setItems(SPECTRUM_NAMES, (d, w) -> {
            double a = SPECTRUM_RANGES[w][0], z = SPECTRUM_RANGES[w][1];
            r.spectrum(a, z, (bins, first, bin) -> showSpectrum(SPECTRUM_NAMES[w], bins, first, bin));
        }).show();
    }

    private void showSpectrum(String title, float[] bins, double first, double bin) {
        if (bins == null || bins.length == 0) return;
        float[] sorted = bins.clone();
        java.util.Arrays.sort(sorted);
        float noise = sorted[sorted.length / 2];
        // strongest peaks, at least 4 bins apart
        List<Integer> peaks = new ArrayList<>();
        Integer[] idx = new Integer[bins.length];
        for (int i = 0; i < idx.length; i++) idx[i] = i;
        java.util.Arrays.sort(idx, (x, y) -> Float.compare(bins[y], bins[x]));
        for (int i : idx) {
            if (bins[i] - noise < 6 || peaks.size() >= 25) break;
            boolean near = false;
            for (int p : peaks) if (Math.abs(p - i) < 4) near = true;
            if (!near) peaks.add(i);
        }
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        SpectrumView sv = new SpectrumView(this, bins, noise);
        sv.setContentDescription(title + ". " + getString(R.string.strongest_signals) + ": " + peaks.size());
        l.addView(sv, new LinearLayout.LayoutParams(-1, dp(this, 160)));
        l.addView(header(getString(R.string.strongest_signals), 18));
        ListView lv = new ListView(this);
        List<String> t = new ArrayList<>();
        List<Long> fr = new ArrayList<>();
        for (int i : peaks) {
            long f = Math.round(first + i * bin);
            fr.add(f);
            t.add(getString(R.string.db_above, Band.format(f) + ", " + Band.bandName(f), Math.round(bins[i] - noise)));
        }
        lv.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, t));
        l.addView(lv, new LinearLayout.LayoutParams(-1, dp(this, 320)));
        AlertDialog dlg = new AlertDialog.Builder(this).setTitle(title).setView(l).setNegativeButton(R.string.close, null).show();
        lv.setOnItemClickListener((p, v, pos, id) -> { dlg.dismiss(); r.tuneSmart(fr.get(pos)); show(Tab.NOW); });
    }

    static final class SpectrumView extends View {
        private final float[] bins; private final float noise; private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        SpectrumView(Context c, float[] b, float n) { super(c); bins = b; noise = n; p.setStrokeWidth(2); }
        @Override protected void onDraw(Canvas cv) {
            cv.drawColor(Color.rgb(16, 20, 28));
            float lo = noise - 6, hi = noise + 50;
            float w = getWidth(), h = getHeight();
            p.setColor(Color.rgb(90, 200, 250));
            for (int x = 0; x < w; x++) {
                int a = (int) ((long) x * bins.length / (long) w), z = Math.max(a + 1, (int) ((long) (x + 1) * bins.length / (long) w));
                float m = -200;
                for (int i = a; i < z && i < bins.length; i++) m = Math.max(m, bins[i]);
                float y = h - (m - lo) / (hi - lo) * h;
                cv.drawLine(x, h, x, Math.max(0, Math.min(h, y)), p);
            }
        }
    }

    // ------------------------------------------------------------------ helpers
    interface IntCb { void on(int v); }
    private AdapterView.OnItemSelectedListener sel(IntCb cb) {
        return new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) { if (!updating) cb.on(pos); }
            @Override public void onNothingSelected(AdapterView<?> p) { }
        };
    }
    private LinearLayout row() { LinearLayout l = new LinearLayout(this); l.setOrientation(LinearLayout.HORIZONTAL); return l; }
    private View scroll(View v) { HorizontalScrollView h = new HorizontalScrollView(this); h.addView(v); return h; }
    private Button btn(String text, int desc, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setContentDescription(getString(desc));
        b.setOnClickListener(l);
        return b;
    }
    private Spinner spinner(int desc, String[] items) {
        Spinner s = new Spinner(this);
        s.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, items));
        s.setContentDescription(getString(desc));
        return s;
    }

    private String statusText() {
        if (r.decoder >= 0) return r.decoderTitle(r.decoder) + ", " + Band.format(r.freq) + ". " + getString(R.string.signal_fmt, Math.round(r.snr));
        return r.statusText();
    }

    private void tuneTyped() {
        long f = Band.parse(freqEdit.getText().toString(), UNITS[unitSpin.getSelectedItemPosition()]);
        if (f <= 0) { r.say(getString(R.string.bad_freq)); return; }
        r.tuneSmart(f);
        freqEdit.setText("");
    }

    private void chooseAm() {
        String[] names = {getString(R.string.lw), getString(R.string.mw), getString(R.string.sw)};
        new AlertDialog.Builder(this).setTitle(R.string.scan_am).setItems(names, (d, w) -> r.scanAM(Radio.AM_BANDS[w])).show();
    }

    private void chooseAll() {
        String[] names = {getString(R.string.all_vhf), getString(R.string.all_hf), getString(R.string.all_both)};
        new AlertDialog.Builder(this).setTitle(R.string.scan_all)
            .setItems(names, (d, w) -> r.scanAll(w != 0, w != 1)).show();
    }

    private void saveMemory() {
        EditText name = new EditText(this);
        name.setHint(R.string.name);
        String def = r.ps;
        if (r.decoder == Native.DAB && r.currentDab() != null) def = r.currentDab().label;
        name.setText(def);
        name.setContentDescription(getString(R.string.name));
        new AlertDialog.Builder(this).setTitle(getString(R.string.save_memory) + ": " + Band.format(r.freq)).setView(name)
            .setPositiveButton(R.string.save, (d, w) -> r.saveMemory(name.getText().toString().trim()))
            .setNegativeButton(R.string.cancel, null).show();
    }

    private void stationMenu(Radio.Station s) {
        if (s.memory) {
            new AlertDialog.Builder(this).setTitle(s.title())
                .setItems(new String[]{getString(R.string.listen), getString(R.string.rename), getString(R.string.delete)}, (d, w) -> {
                    if (w == 0) { r.play(s); show(Tab.NOW); }
                    else if (w == 1) rename(s);
                    else r.deleteMemory(s);
                }).show();
        } else {
            new AlertDialog.Builder(this).setTitle(s.title())
                .setItems(new String[]{getString(R.string.listen), getString(R.string.save_memory)}, (d, w) -> {
                    r.play(s);
                    if (w == 1) r.saveMemory(s.name);
                    show(Tab.NOW);
                }).show();
        }
    }

    private void rename(Radio.Station s) {
        EditText name = new EditText(this);
        name.setText(s.name);
        name.setContentDescription(getString(R.string.name));
        new AlertDialog.Builder(this).setTitle(R.string.rename).setView(name)
            .setPositiveButton(R.string.save, (d, w) -> r.renameMemory(s, name.getText().toString().trim()))
            .setNegativeButton(R.string.cancel, null).show();
    }

    private void settings() {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(this, 16);
        l.setPadding(pad, pad, pad, pad);
        android.content.SharedPreferences p = r.prefs();
        TextView gl = new TextView(this);
        SeekBar gain = new SeekBar(this);
        gain.setMax(496);
        gain.setProgress(Math.round(r.gainDb() * 10));
        gain.setEnabled(!r.gainAuto());
        gain.setContentDescription(getString(R.string.gain));
        gl.setText(getString(R.string.gain) + ": " + String.format(Locale.US, "%.1f dB", r.gainDb()));
        gain.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar s, int v, boolean u) {
                if (!u) return;
                p.edit().putFloat("gainDb", v / 10f).apply();
                gl.setText(getString(R.string.gain) + ": " + String.format(Locale.US, "%.1f dB", v / 10f));
                r.applyAll();
            }
            @Override public void onStartTrackingTouch(SeekBar s) { }
            @Override public void onStopTrackingTouch(SeekBar s) { }
        });
        l.addView(check(R.string.auto_gain, r.gainAuto(), v -> { p.edit().putBoolean("gainAuto", v).apply(); gain.setEnabled(!v); r.applyAll(); }));
        l.addView(gl);
        l.addView(gain);
        l.addView(btnWide(R.string.optimize_gain, () -> r.optimizeGain()));
        l.addView(check(R.string.stereo, r.stereoOn(), v -> { p.edit().putBoolean("stereo", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.adaptive_fm, r.adaptiveFm(), v -> { p.edit().putBoolean("adaptiveFm", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.fm_eq, r.fmEq(), v -> { p.edit().putBoolean("fmEq", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.fm_ims, r.fmIms(), v -> { p.edit().putBoolean("fmIms", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.soft_mute, r.softMute(), v -> { p.edit().putBoolean("softMute", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.noise_blanker, r.nb(), v -> { p.edit().putBoolean("nb", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.sync_am, r.sam(), v -> { p.edit().putBoolean("sam", v).apply(); r.applyAll(); }));
        l.addView(check(R.string.announce_dls, p.getBoolean("announceDls", false), v -> p.edit().putBoolean("announceDls", v).apply()));
        Spinner nr = spinner(R.string.noise_reduction, new String[]{
            getString(R.string.noise_reduction) + ": " + getString(R.string.off), getString(R.string.noise_reduction) + ": 1",
            getString(R.string.noise_reduction) + ": 2", getString(R.string.noise_reduction) + ": 3"});
        nr.setSelection(r.nr());
        nr.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> a, View v, int pos, long id) { p.edit().putInt("nr", pos).apply(); r.applyAll(); }
            @Override public void onNothingSelected(AdapterView<?> a) { }
        });
        l.addView(nr);
        Spinner sq = spinner(R.string.squelch, new String[]{getString(R.string.squelch) + ": " + getString(R.string.off),
            getString(R.string.squelch) + ": 6 dB", getString(R.string.squelch) + ": 10 dB", getString(R.string.squelch) + ": 15 dB"});
        int[] sqv = {0, 6, 10, 15};
        int cur = 0;
        for (int i = 0; i < sqv.length; i++) if (sqv[i] == r.squelch()) cur = i;
        sq.setSelection(cur);
        sq.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> a, View v, int pos, long id) { p.edit().putInt("squelch", sqv[pos]).apply(); r.applyAll(); }
            @Override public void onNothingSelected(AdapterView<?> a) { }
        });
        l.addView(sq);
        l.addView(check(R.string.bias_tee, r.bias(), v -> { p.edit().putBoolean("bias", v).apply(); r.applyAll(); }));
        LinearLayout ppmRow = row();
        TextView pl = new TextView(this);
        pl.setText(R.string.ppm);
        ppmRow.addView(pl);
        EditText ppm = new EditText(this);
        ppm.setInputType(InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_SIGNED);
        ppm.setText(String.valueOf(r.ppm()));
        ppm.setContentDescription(getString(R.string.ppm));
        ppmRow.addView(ppm, new LinearLayout.LayoutParams(0, -2, 1));
        l.addView(ppmRow);
        ScrollView sv = new ScrollView(this);
        sv.addView(l);
        new AlertDialog.Builder(this).setTitle(R.string.settings).setView(sv)
            .setPositiveButton(R.string.close, (d, w) -> {
                try { p.edit().putInt("ppm", Integer.parseInt(ppm.getText().toString().trim())).apply(); } catch (Exception ignored) { }
                r.applyAll();
            }).show();
    }

    interface BoolCb { void on(boolean v); }
    private CheckBox check(int text, boolean on, BoolCb cb) {
        CheckBox c = new CheckBox(this);
        c.setText(text);
        c.setChecked(on);
        c.setOnCheckedChangeListener((v, b) -> cb.on(b));
        return c;
    }
    private Button btnWide(int text, Runnable a) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setOnClickListener(v -> a.run());
        return b;
    }

    // ------------------------------------------------------------------ lifecycle
    @Override protected void onStart() {
        super.onStart();
        r.addListener(this);
        r.announcer = t -> getWindow().getDecorView().announceForAccessibility(t);
        r.connect();
        onRadioChanged();
    }

    @Override protected void onStop() {
        r.removeListener(this);
        r.announcer = null;
        super.onStop();
    }

    @Override public boolean onKeyDown(int code, KeyEvent ev) {
        if (freqEdit.hasFocus()) return super.onKeyDown(code, ev);
        boolean dab = r.decoder == Native.DAB;
        switch (code) {
            case KeyEvent.KEYCODE_DPAD_LEFT: if (ev.isCtrlPressed()) { if (dab) r.stepDab(-1); else r.seek(-1); return true; } break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: if (ev.isCtrlPressed()) { if (dab) r.stepDab(1); else r.seek(1); return true; } break;
            case KeyEvent.KEYCODE_MEDIA_NEXT: if (dab) r.stepDab(1); else r.seek(1); return true;
            case KeyEvent.KEYCODE_MEDIA_PREVIOUS: if (dab) r.stepDab(-1); else r.seek(-1); return true;
        }
        return super.onKeyDown(code, ev);
    }

    @Override public void onRadioChanged() {
        updating = true;
        busyView.setText(r.busy ? r.busyText + " " + r.progress + " %" : "");
        busyStop.setVisibility(r.busy ? View.VISIBLE : View.GONE);
        if (tab == Tab.NOW) updateNow();
        else if (tab == Tab.LIBRARY) updateLibrary();
        else if (tab == Tab.EVENTS) updateEvents();
        updating = false;
    }

    private void updateNow() {
        boolean dec = r.decoder >= 0;
        String ft;
        switch (r.deviceState) {
            case NONE: ft = getString(R.string.no_device); break;
            case PERMISSION: ft = getString(R.string.permission); break;
            case CONNECTING: ft = getString(R.string.connecting); break;
            case BUSY: ft = getString(R.string.busy_device) + " (" + r.deviceError + ")"; break;
            case LOST: ft = getString(R.string.lost); break;
            default:
                if (dec && r.decoder == Native.DAB) { Radio.DabService s = r.currentDab(); ft = (s != null ? s.label : getString(R.string.act_dab)) + "  " + Radio.dabBlock(r.freq); }
                else if (dec) ft = getString(R.string.decoding) + ": " + r.decoderTitle(r.decoder);
                else ft = Band.format(r.freq) + "  " + Band.MODES[r.mode] + (r.ps.isEmpty() ? "" : "  " + r.ps);
        }
        if (!ft.equals(lastFreqText)) { freqView.setText(ft); lastFreqText = ft; }
        String info = "";
        if (r.deviceState == Radio.DeviceState.READY) {
            if (dec) info = getString(R.string.signal_fmt, Math.round(r.snr)) + (r.decoder == Native.DAB && !r.dabDls.isEmpty() ? "\n" + r.dabDls : "");
            else info = getString(R.string.signal_fmt, Math.round(r.snr)) + (r.mode == Native.WFM && r.stereo ? ", " + getString(R.string.stereo) : "")
              + (r.overload ? ", " + getString(R.string.overload) : "")
              + (r.mode == Native.WFM && r.snr >= 6 ? "\n" + getString(R.string.fm_quality_fmt, Math.round(r.multipath), Math.round(r.usn),
                    String.format(Locale.US, "%+.1f", r.offsetKhz), Band.formatBw(r.fmBwNow)) : "")
              + (r.ptyName.isEmpty() ? "" : "\n" + r.ptyName)
              + (r.rt.isEmpty() ? "" : "\n" + r.rt) + "\n" + Band.bandName(r.freq);
        }
        if (!info.equals(lastInfo)) { infoView.setText(info); lastInfo = info; }
        stopDecBtn.setVisibility(dec ? View.VISIBLE : View.GONE);
        analogControls.setVisibility(dec ? View.GONE : View.VISIBLE);
        muteBtn.setText(r.muted ? R.string.unmute : R.string.mute);
        muteBtn.setContentDescription(getString(r.muted ? R.string.unmute : R.string.mute));
        boolean recOn = r.recordingPath != null;
        recBtn.setText(recOn ? R.string.stop_recording : R.string.record);
        recBtn.setContentDescription(getString(recOn ? R.string.stop_recording : R.string.record));
        recBtn.setVisibility(recOn || r.canRecord() ? View.VISIBLE : View.GONE);
        if (dec) return;
        if (modeSpin.getSelectedItemPosition() != r.mode) modeSpin.setSelection(r.mode);
        int[] bws = Band.BANDWIDTHS[r.mode];
        String[] bl = new String[bws.length];
        int bsel = 0;
        for (int i = 0; i < bws.length; i++) { bl[i] = getString(R.string.bandwidth) + " " + Band.formatBw(bws[i]); if (bws[i] == r.bw) bsel = i; }
        if (bwSpin.getAdapter() == null || bwSpin.getAdapter().getCount() != bl.length || !bl[0].equals(bwSpin.getAdapter().getItem(0)))
            bwSpin.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, bl));
        if (bwSpin.getSelectedItemPosition() != bsel) bwSpin.setSelection(bsel);
        for (int i = 0; i < STEPS.length; i++) if (STEPS[i] == r.step && stepSpin.getSelectedItemPosition() != i) stepSpin.setSelection(i);
    }
}
