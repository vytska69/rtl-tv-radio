package lt.rtlradio;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * RTL Radio main screen. Built for TalkBack: plain buttons and lists, no text that changes under the
 * finger; changes are announced once (station name, scan results) and "Status" reads everything.
 */
public class MainActivity extends Activity implements Radio.Listener {
    private Radio r;
    private TextView freqView, infoView, busyView;
    private EditText freqEdit;
    private Spinner unitSpin, modeSpin, bwSpin, stepSpin;
    private Button muteBtn, stopBtn;
    private ListView list;
    private ArrayAdapter<String> adapter;
    private final List<Radio.Station> shown = new ArrayList<>();
    private String lastFreqText = "", lastInfo = "", lastListSig = "";
    private boolean updating;
    private static final int[] STEPS = {100, 500, 1000, 5000, 9000, 10000, 12500, 25000, 100000, 1000000};
    private static final String[] UNITS = {"auto", "Hz", "kHz", "MHz"};

    static int dp(Context c, int v) { return Math.round(v * c.getResources().getDisplayMetrics().density); }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        r = Radio.get();
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(this, 10);
        root.setPadding(pad, pad, pad, pad);

        freqView = new TextView(this);
        freqView.setTextSize(28);
        root.addView(freqView);
        infoView = new TextView(this);
        infoView.setTextSize(16);
        root.addView(infoView);
        busyView = new TextView(this);
        root.addView(busyView);

        LinearLayout tuneRow = row();
        tuneRow.addView(btn("◀", R.string.step_down, v -> r.stepBy(-1)));
        tuneRow.addView(btn("▶", R.string.step_up, v -> r.stepBy(1)));
        tuneRow.addView(btn("⏪", R.string.seek_down, v -> r.seek(-1)));
        tuneRow.addView(btn("⏩", R.string.seek_up, v -> r.seek(1)));
        tuneRow.addView(btn(getString(R.string.status), R.string.status, v -> r.say(r.statusText())));
        root.addView(scroll(tuneRow));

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
        root.addView(entry);

        LinearLayout modes = row();
        modeSpin = spinner(R.string.mode, Band.MODES);
        modes.addView(modeSpin);
        bwSpin = spinner(R.string.bandwidth, new String[0]);
        modes.addView(bwSpin);
        String[] st = new String[STEPS.length];
        for (int i = 0; i < STEPS.length; i++) st[i] = getString(R.string.step) + " " + Band.formatBw(STEPS[i]);
        stepSpin = spinner(R.string.step, st);
        modes.addView(stepSpin);
        root.addView(scroll(modes));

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

        LinearLayout tasks = row();
        tasks.addView(btn(getString(R.string.scan_fm), R.string.scan_fm, v -> r.scanFM()));
        tasks.addView(btn(getString(R.string.scan_am), R.string.scan_am, v -> chooseAm()));
        tasks.addView(btn(getString(R.string.scan_all), R.string.scan_all, v -> chooseAll()));
        tasks.addView(btn(getString(R.string.save_memory), R.string.save_memory, v -> saveMemory()));
        tasks.addView(btn(getString(R.string.settings), R.string.settings, v -> settings()));
        stopBtn = btn(getString(R.string.stop), R.string.stop, v -> r.cancelBusy());
        tasks.addView(stopBtn);
        root.addView(scroll(tasks));

        list = new ListView(this);
        adapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, new ArrayList<>());
        list.setAdapter(adapter);
        list.setOnItemClickListener((p, v, pos, id) -> { if (pos < shown.size() && shown.get(pos) != null) r.play(shown.get(pos)); });
        list.setOnItemLongClickListener((p, v, pos, id) -> { if (pos < shown.size() && shown.get(pos) != null) stationMenu(shown.get(pos)); return true; });
        root.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));

        Insets.apply(root);
        setContentView(root);

        modeSpin.setOnItemSelectedListener(sel(pos -> { if (pos != r.mode) r.setMode(pos); }));
        bwSpin.setOnItemSelectedListener(sel(pos -> {
            int[] bws = Band.BANDWIDTHS[r.mode];
            if (pos < bws.length && bws[pos] != r.bw) r.setBandwidth(bws[pos]);
        }));
        stepSpin.setOnItemSelectedListener(sel(pos -> { if (STEPS[pos] != r.step) r.setStep(STEPS[pos]); }));
        unitSpin.setOnItemSelectedListener(sel(pos -> r.prefs().edit().putInt("unit", pos).apply()));

        if (Build.VERSION.SDK_INT >= 33) requestPermissions(new String[]{"android.permission.POST_NOTIFICATIONS"}, 1);
    }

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
        name.setText(r.ps);
        name.setContentDescription(getString(R.string.name));
        new AlertDialog.Builder(this).setTitle(getString(R.string.save_memory) + ": " + Band.format(r.freq)).setView(name)
            .setPositiveButton(R.string.save, (d, w) -> r.saveMemory(name.getText().toString().trim()))
            .setNegativeButton(R.string.cancel, null).show();
    }

    private void stationMenu(Radio.Station s) {
        if (s.memory) {
            new AlertDialog.Builder(this).setTitle(s.title())
                .setItems(new String[]{getString(R.string.listen), getString(R.string.delete)}, (d, w) -> { if (w == 0) r.play(s); else r.deleteMemory(s); }).show();
        } else {
            new AlertDialog.Builder(this).setTitle(s.title())
                .setItems(new String[]{getString(R.string.listen), getString(R.string.save_memory)}, (d, w) -> {
                    if (w == 0) r.play(s); else { r.play(s); r.saveMemory(s.name); }
                }).show();
        }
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
        switch (code) {
            case KeyEvent.KEYCODE_DPAD_LEFT: if (ev.isCtrlPressed()) { r.seek(-1); return true; } break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: if (ev.isCtrlPressed()) { r.seek(1); return true; } break;
            case KeyEvent.KEYCODE_MEDIA_NEXT: r.seek(1); return true;
            case KeyEvent.KEYCODE_MEDIA_PREVIOUS: r.seek(-1); return true;
        }
        return super.onKeyDown(code, ev);
    }

    @Override public void onRadioChanged() {
        updating = true;
        String ft;
        switch (r.deviceState) {
            case NONE: ft = getString(R.string.no_device); break;
            case PERMISSION: ft = getString(R.string.permission); break;
            case CONNECTING: ft = getString(R.string.connecting); break;
            case BUSY: ft = getString(R.string.busy_device) + " (" + r.deviceError + ")"; break;
            case LOST: ft = getString(R.string.lost); break;
            default: ft = Band.format(r.freq) + "  " + Band.MODES[r.mode] + (r.ps.isEmpty() ? "" : "  " + r.ps);
        }
        if (!ft.equals(lastFreqText)) { freqView.setText(ft); lastFreqText = ft; }
        String info = r.deviceState == Radio.DeviceState.READY
            ? getString(R.string.signal_fmt, Math.round(r.snr)) + (r.mode == Native.WFM && r.stereo ? ", " + getString(R.string.stereo) : "")
              + (r.overload ? ", " + getString(R.string.overload) : "")
              + (r.mode == Native.WFM && r.snr >= 6 ? "\n" + getString(R.string.fm_quality_fmt, Math.round(r.multipath), Math.round(r.usn),
                    String.format(Locale.US, "%+.1f", r.offsetKhz), Band.formatBw(r.fmBwNow)) : "")
              + (r.ptyName.isEmpty() ? "" : "\n" + r.ptyName)
              + (r.rt.isEmpty() ? "" : "\n" + r.rt) + "\n" + Band.bandName(r.freq)
            : "";
        if (!info.equals(lastInfo)) { infoView.setText(info); lastInfo = info; }
        busyView.setText(r.busy ? r.busyText + " " + r.progress + " %" : "");
        stopBtn.setEnabled(r.busy);
        muteBtn.setText(r.muted ? R.string.unmute : R.string.mute);
        muteBtn.setContentDescription(getString(r.muted ? R.string.unmute : R.string.mute));
        if (modeSpin.getSelectedItemPosition() != r.mode) modeSpin.setSelection(r.mode);
        int[] bws = Band.BANDWIDTHS[r.mode];
        String[] bl = new String[bws.length];
        int bsel = 0;
        for (int i = 0; i < bws.length; i++) { bl[i] = getString(R.string.bandwidth) + " " + Band.formatBw(bws[i]); if (bws[i] == r.bw) bsel = i; }
        if (bwSpin.getAdapter() == null || bwSpin.getAdapter().getCount() != bl.length || !bl[0].equals(bwSpin.getAdapter().getItem(0)))
            bwSpin.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, bl));
        if (bwSpin.getSelectedItemPosition() != bsel) bwSpin.setSelection(bsel);
        for (int i = 0; i < STEPS.length; i++) if (STEPS[i] == r.step && stepSpin.getSelectedItemPosition() != i) stepSpin.setSelection(i);
        // list: memories, then last scan; rebuilt only when it changes (keeps TalkBack focus)
        StringBuilder sig = new StringBuilder();
        for (Radio.Station s : r.memories) sig.append(s.freq).append(s.name).append(';');
        sig.append('|');
        for (Radio.Station s : r.stations) sig.append(s.freq).append(s.name).append(';');
        if (!sig.toString().equals(lastListSig)) {
            lastListSig = sig.toString();
            shown.clear();
            List<String> t = new ArrayList<>();
            if (!r.memories.isEmpty()) { shown.add(null); t.add(getString(R.string.memories)); }
            for (Radio.Station s : r.memories) { shown.add(s); t.add(s.title()); }
            if (!r.stations.isEmpty()) { shown.add(null); t.add(getString(R.string.stations)); }
            for (Radio.Station s : r.stations) { shown.add(s); t.add(s.title() + ", " + Band.MODES[s.mode]); }
            adapter.clear();
            adapter.addAll(t);
        }
        updating = false;
    }
}
