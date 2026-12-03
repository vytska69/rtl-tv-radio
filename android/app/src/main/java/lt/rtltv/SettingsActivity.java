package lt.rtltv;

import android.app.Activity;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.text.Editable;
import android.text.TextWatcher;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.Locale;

import static lt.rtltv.MainActivity.dp;

public class SettingsActivity extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        Engine e = Engine.get();
        SharedPreferences p = e.prefs();
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(this, 14), dp(this, 14), dp(this, 14), dp(this, 14));

        root.addView(check(R.string.announce, e.announce(), v -> p.edit().putBoolean("announce", v).apply()));
        root.addView(check(R.string.start_last, e.startLast(), v -> p.edit().putBoolean("startLast", v).apply()));
        root.addView(check(R.string.deinterlace, e.deinterlace(), v -> p.edit().putBoolean("deinterlace", v).apply()));
        TextView al = new TextView(this);
        al.setText(R.string.audio_lang);
        root.addView(al);
        EditText lang = new EditText(this);
        lang.setText(e.audioLang());
        lang.setContentDescription(getString(R.string.audio_lang));
        lang.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int a, int c, int d) { }
            public void onTextChanged(CharSequence s, int a, int c, int d) { }
            public void afterTextChanged(Editable s) { p.edit().putString("audioLang", s.toString().trim()).apply(); }
        });
        root.addView(lang);

        TextView gainLabel = new TextView(this);
        SeekBar gain = new SeekBar(this);
        gain.setMax(496);
        gain.setProgress(Math.round(e.gainDb() * 10));
        gain.setEnabled(!e.gainAuto());
        gainLabel.setText(getString(R.string.gain, String.format(Locale.US, "%.1f", e.gainDb())));
        gain.setContentDescription(gainLabel.getText());
        root.addView(check(R.string.auto_boost, e.autoBoost(), v -> p.edit().putBoolean("autoBoost", v).apply()));
        root.addView(check(R.string.auto_gain, e.gainAuto(), v -> { p.edit().putBoolean("gainAuto", v).apply(); gain.setEnabled(!v); e.applyGain(); }));
        gain.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar s, int v, boolean user) {
                gainLabel.setText(getString(R.string.gain, String.format(Locale.US, "%.1f", v / 10.0)));
                gain.setContentDescription(gainLabel.getText());
                if (user) { p.edit().putFloat("gainDb", v / 10f).apply(); e.applyGain(); }
            }
            public void onStartTrackingTouch(SeekBar s) { }
            public void onStopTrackingTouch(SeekBar s) { }
        });
        root.addView(gainLabel);
        root.addView(gain);
        root.addView(check(R.string.bias, e.bias(), v -> { p.edit().putBoolean("bias", v).apply(); e.applyBias(); }));

        Button report = new Button(this);
        report.setText(R.string.report);
        report.setAllCaps(false);
        report.setOnClickListener(v -> MainActivity.showReport(this, e));
        root.addView(report);

        ScrollView sv = new ScrollView(this);
        sv.addView(root);
        Insets.apply(sv);
        setContentView(sv);
    }

    interface BoolCb { void set(boolean v); }

    private CheckBox check(int id, boolean v, BoolCb cb) {
        CheckBox c = new CheckBox(this);
        c.setText(id);
        c.setChecked(v);
        c.setOnCheckedChangeListener((x, on) -> cb.set(on));
        return c;
    }
}
