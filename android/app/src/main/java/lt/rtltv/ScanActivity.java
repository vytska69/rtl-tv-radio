package lt.rtltv;

import android.app.Activity;
import android.os.Bundle;
import android.text.InputType;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

import static lt.rtltv.MainActivity.dp;

/** Automatic scan and the radio-style manual tuner. */
public class ScanActivity extends Activity implements Engine.Listener {
    private Engine e;
    private LinearLayout autoBox, manualBox;
    private ProgressBar progress;
    private Button startBtn;
    private ArrayAdapter<String> logAdapter, svcAdapter;
    private TextView dial, signal, message;
    private int lastLog = -1;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        e = Engine.get();
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(this, 10), dp(this, 10), dp(this, 10), dp(this, 10));

        LinearLayout tabs = new LinearLayout(this);
        Button ta = new Button(this); ta.setText(R.string.automatic); ta.setAllCaps(false);
        Button tm = new Button(this); tm.setText(R.string.manual); tm.setAllCaps(false);
        tabs.addView(ta, new LinearLayout.LayoutParams(0, -2, 1));
        tabs.addView(tm, new LinearLayout.LayoutParams(0, -2, 1));
        root.addView(tabs);

        // ---- automatic
        autoBox = new LinearLayout(this);
        autoBox.setOrientation(LinearLayout.VERTICAL);
        Spinner region = new Spinner(this);
        region.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, new String[]{getString(R.string.europe), getString(R.string.australia)}));
        region.setContentDescription(getString(R.string.region));
        region.setSelection("au".equals(e.prefs().getString("region", "eu")) ? 1 : 0);
        autoBox.addView(label(R.string.region));
        autoBox.addView(region);
        CheckBox uhf = check(R.string.uhf, e.prefs().getBoolean("uhf", true));
        CheckBox vhf = check(R.string.vhf, e.prefs().getBoolean("vhf", false));
        CheckBox keep = check(R.string.keep, e.prefs().getBoolean("keep", false));
        autoBox.addView(uhf); autoBox.addView(vhf); autoBox.addView(keep);
        startBtn = new Button(this);
        startBtn.setAllCaps(false);
        startBtn.setOnClickListener(v -> {
            if (e.scanning) { e.cancelLongTask(); return; }
            String r = region.getSelectedItemPosition() == 1 ? "au" : "eu";
            e.prefs().edit().putString("region", r).putBoolean("uhf", uhf.isChecked()).putBoolean("vhf", vhf.isChecked()).putBoolean("keep", keep.isChecked()).apply();
            e.autoScan(Engine.plan(r, vhf.isChecked(), uhf.isChecked()), keep.isChecked());
        });
        autoBox.addView(startBtn);
        progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        autoBox.addView(progress);
        ListView log = new ListView(this);
        logAdapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, new ArrayList<>());
        log.setAdapter(logAdapter);
        autoBox.addView(log, new LinearLayout.LayoutParams(-1, 0, 1));
        root.addView(autoBox, new LinearLayout.LayoutParams(-1, 0, 1));

        // ---- manual (radio style)
        manualBox = new LinearLayout(this);
        manualBox.setOrientation(LinearLayout.VERTICAL);
        Spinner band = new Spinner(this);
        band.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, new String[]{"UHF", "VHF"}));
        band.setContentDescription("UHF / VHF");
        manualBox.addView(band);
        CheckBox speak = check(R.string.speak_results, e.tunerSpeak);
        speak.setOnCheckedChangeListener((v, c) -> e.tunerSpeak = c);
        manualBox.addView(speak);
        LinearLayout dialRow = new LinearLayout(this);
        dialRow.setGravity(Gravity.CENTER_VERTICAL);
        dialRow.addView(small("⏮", R.string.seek_down, v -> e.tunerSeek(-1)));
        dialRow.addView(small("◀", R.string.step_down, v -> e.tunerStep(-1)));
        dial = new TextView(this);
        dial.setTextSize(28);
        dial.setGravity(Gravity.CENTER);
        dial.setFocusable(true);
        dial.setOnKeyListener((v, code, ev) -> {
            if (ev.getAction() != KeyEvent.ACTION_DOWN) return false;
            if (code == KeyEvent.KEYCODE_DPAD_LEFT) { if (ev.isAltPressed()) e.tunerSeek(-1); else e.tunerStep(-1); return true; }
            if (code == KeyEvent.KEYCODE_DPAD_RIGHT) { if (ev.isAltPressed()) e.tunerSeek(1); else e.tunerStep(1); return true; }
            return false;
        });
        dialRow.addView(dial, new LinearLayout.LayoutParams(0, -2, 1));
        dialRow.addView(small("▶", R.string.step_up, v -> e.tunerStep(1)));
        dialRow.addView(small("⏭", R.string.seek_up, v -> e.tunerSeek(1)));
        manualBox.addView(dialRow);
        signal = new TextView(this);
        signal.setTextSize(16);
        manualBox.addView(signal);
        message = new TextView(this);
        manualBox.addView(message);
        ListView svc = new ListView(this);
        svcAdapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, new ArrayList<>());
        svc.setAdapter(svcAdapter);
        svc.setOnItemClickListener((p, v, pos, id) -> e.preview(e.manualServices.get(pos)));
        svc.setOnItemLongClickListener((p, v, pos, id) -> { Channel c = e.manualServices.get(pos); e.saveChannel(c); e.say(getString(R.string.saved) + ": " + c.name, false); return true; });
        manualBox.addView(svc, new LinearLayout.LayoutParams(-1, 0, 1));
        Button saveAll = new Button(this);
        saveAll.setText(R.string.save_all);
        saveAll.setAllCaps(false);
        saveAll.setOnClickListener(v -> { for (Channel c : new ArrayList<>(e.manualServices)) e.saveChannel(c); e.say(getString(R.string.saved), false); });
        manualBox.addView(saveAll);
        CheckBox speakSig = check(R.string.speak_signal, false);
        speakSig.setOnCheckedChangeListener((v, c) -> e.speakSignal = c);
        manualBox.addView(speakSig);
        CheckBox tone = check(R.string.aim_tone, false);
        tone.setOnCheckedChangeListener((v, c) -> e.setAimTone(c));
        manualBox.addView(tone);
        CheckBox voice = check(R.string.aim_voice, false);
        voice.setOnCheckedChangeListener((v, c) -> e.setAimVoice(c));
        manualBox.addView(voice);
        LinearLayout exact = new LinearLayout(this);
        EditText freq = new EditText(this);
        freq.setInputType(InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL);
        freq.setHint(R.string.exact);
        freq.setContentDescription(getString(R.string.exact));
        exact.addView(freq, new LinearLayout.LayoutParams(0, -2, 1));
        Spinner bw = new Spinner(this);
        bw.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, new String[]{"8 MHz", "7 MHz", "6 MHz"}));
        bw.setContentDescription(getString(R.string.bandwidth));
        exact.addView(bw);
        Button tune = new Button(this);
        tune.setText(R.string.tune);
        tune.setAllCaps(false);
        tune.setOnClickListener(v -> {
            try { e.tunerExact(Double.parseDouble(freq.getText().toString().replace(',', '.')), 8 - bw.getSelectedItemPosition()); } catch (Exception ignored) { }
        });
        exact.addView(tune);
        manualBox.addView(exact);
        root.addView(manualBox, new LinearLayout.LayoutParams(-1, 0, 1));

        band.setOnItemSelectedListener(new android.widget.AdapterView.OnItemSelectedListener() {
            boolean first = true;
            @Override public void onItemSelected(android.widget.AdapterView<?> p, View v, int pos, long id) {
                String r = e.prefs().getString("region", "eu");
                e.setTunerPlan(Engine.plan(r, pos == 1, pos == 0));
                if (!first) e.tunerGo(e.tunerIndex);
                first = false;
            }
            @Override public void onNothingSelected(android.widget.AdapterView<?> p) { }
        });

        ta.setOnClickListener(v -> showTab(false));
        tm.setOnClickListener(v -> showTab(true));
        showTab(false);
        Insets.apply(root);
        setContentView(root);
    }

    private void showTab(boolean manual) {
        autoBox.setVisibility(manual ? View.GONE : View.VISIBLE);
        manualBox.setVisibility(manual ? View.VISIBLE : View.GONE);
        if (manual) {
            if (e.tunerPlan.isEmpty()) e.setTunerPlan(Engine.plan(e.prefs().getString("region", "eu"), false, true));
            dial.requestFocus();
        } else e.tunerStop();
    }

    private TextView label(int id) { TextView t = new TextView(this); t.setText(id); return t; }
    private CheckBox check(int id, boolean v) { CheckBox c = new CheckBox(this); c.setText(id); c.setChecked(v); return c; }
    private Button small(String t, int desc, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(t);
        b.setContentDescription(getString(desc));
        b.setOnClickListener(l);
        return b;
    }

    @Override protected void onStart() { super.onStart(); e.addListener(this); onEngineChanged(); }
    @Override protected void onStop() {
        e.removeListener(this);
        if (isFinishing()) {
            e.speakSignal = false;
            e.setAimTone(false);
            e.setAimVoice(false);
            e.tunerStop();
            if (e.scanning) e.cancelLongTask();
            boolean saved = false;
            for (Channel c : e.channels) if (c.id().equals(e.currentId)) saved = true;
            if (!saved) { if (!e.channels.isEmpty()) e.play(e.channels.get(0)); else e.stopPlayback(); }
        }
        super.onStop();
    }

    @Override public void onEngineChanged() {
        startBtn.setText(e.scanning ? R.string.stop : R.string.start_scan);
        progress.setMax(Math.max(1, e.scanMax));
        progress.setProgress(e.scanProgress);
        if (e.scanLog.size() != lastLog) {
            lastLog = e.scanLog.size();
            logAdapter.clear();
            logAdapter.addAll(e.scanLog);
        }
        if (e.tunerIndex >= 0 && e.tunerIndex < e.tunerPlan.size()) {
            int[] st = e.tunerPlan.get(e.tunerIndex);
            String t = e.place(st) + (e.tunerSeeking ? " …" : "");
            dial.setText(t);
            dial.setContentDescription(getString(R.string.tuner) + ": " + t);
        }
        signal.setText(e.signalText());
        message.setText(e.manualMessage);
        List<String> names = new ArrayList<>();
        for (Channel c : e.manualServices) names.add(c.name + (c.id().equals(e.currentId) ? " ♪" : "") + (e.isSaved(c) ? " (" + getString(R.string.saved) + ")" : ""));
        if (names.size() != svcAdapter.getCount() || !names.equals(adapterItems())) { svcAdapter.clear(); svcAdapter.addAll(names); }
    }

    private List<String> adapterItems() {
        List<String> l = new ArrayList<>();
        for (int i = 0; i < svcAdapter.getCount(); i++) l.add(svcAdapter.getItem(i));
        return l;
    }
}
