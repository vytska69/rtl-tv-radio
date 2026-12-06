package lt.rtltv;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.text.InputType;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;

import org.videolan.libvlc.MediaPlayer;
import org.videolan.libvlc.util.VLCVideoLayout;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

public class MainActivity extends Activity implements Engine.Listener {
    private Engine e;
    private VLCVideoLayout video;
    private FrameLayout videoBox;
    private TextView status, nowText, signalText;
    private ListView list;
    private ArrayAdapter<String> adapter;
    private final List<Channel> shown = new ArrayList<>();
    private LinearLayout controls;
    private Button recBtn;
    private boolean fullscreen;
    private String typed = "";
    private final Runnable typedRun = () -> {
        try { int n = Integer.parseInt(typed); if (n >= 1 && n <= e.channels.size()) e.play(e.channels.get(n - 1)); } catch (Exception ignored) { }
        typed = "";
    };
    private String lastListSig = "";

    static int dp(Context c, int v) { return Math.round(v * c.getResources().getDisplayMetrics().density); }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        e = Engine.get();
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);

        videoBox = new FrameLayout(this);
        videoBox.setBackgroundColor(Color.BLACK);
        video = new VLCVideoLayout(this);
        videoBox.addView(video, new FrameLayout.LayoutParams(-1, -1));
        status = new TextView(this);
        status.setTextColor(Color.WHITE);
        status.setTextSize(15);
        status.setGravity(Gravity.CENTER);
        status.setPadding(dp(this, 16), dp(this, 8), dp(this, 16), dp(this, 8));
        videoBox.addView(status, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));
        videoBox.setContentDescription(getString(R.string.fullscreen));
        videoBox.setOnClickListener(v -> toggleFullscreen());
        int h = getResources().getDisplayMetrics().widthPixels * 9 / 16;
        root.addView(videoBox, new LinearLayout.LayoutParams(-1, h));

        controls = new LinearLayout(this);
        controls.setOrientation(LinearLayout.VERTICAL);
        nowText = new TextView(this);
        nowText.setTextSize(16);
        nowText.setPadding(dp(this, 10), dp(this, 6), dp(this, 10), 0);
        controls.addView(nowText);
        signalText = new TextView(this);
        signalText.setPadding(dp(this, 10), 0, dp(this, 10), dp(this, 4));
        controls.addView(signalText);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.addView(btn("▲", R.string.prev, v -> e.previous()));
        row.addView(btn("▼", R.string.next, v -> e.next()));
        row.addView(btn(getString(R.string.audio), R.string.audio, v -> chooseAudio()));
        row.addView(btn(getString(R.string.subtitles), R.string.subtitles, v -> chooseSubs()));
        recBtn = btn(getString(R.string.record), R.string.record, v -> e.toggleRecording());
        row.addView(recBtn);
        row.addView(btn(getString(R.string.guide), R.string.guide, v -> startActivity(new Intent(this, EpgActivity.class))));
        row.addView(btn(getString(R.string.scan), R.string.scan, v -> startActivity(new Intent(this, ScanActivity.class))));
        row.addView(btn(getString(R.string.info), R.string.info, v -> showInfo()));
        row.addView(btn(getString(R.string.boost), R.string.boost, v -> { if (e.boosting) e.cancelBoost(); else e.boostSignal(false); }));
        row.addView(btn(getString(R.string.aim_tone_short), R.string.aim_tone, v -> {
            boolean on = !e.aimTone.running();
            e.setAimTone(on);
            e.say(getString(on ? R.string.aim_tone_on : R.string.aim_tone_off), false);
        }));
        row.addView(btn(getString(R.string.aim_voice_short), R.string.aim_voice, v -> {
            boolean on = !e.aimVoice;
            e.say(getString(on ? R.string.aim_voice_on : R.string.aim_voice_off), true);
            e.setAimVoice(on);
        }));
        row.addView(btn(getString(R.string.settings), R.string.settings, v -> startActivity(new Intent(this, SettingsActivity.class))));
        HorizontalScrollView hs = new HorizontalScrollView(this);
        hs.addView(row);
        controls.addView(hs);

        list = new ListView(this);
        list.setContentDescription(getString(R.string.channels));
        adapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_activated_1, new ArrayList<>());
        list.setAdapter(adapter);
        list.setChoiceMode(ListView.CHOICE_MODE_SINGLE);
        list.setOnItemClickListener((p, v, pos, id) -> e.play(shown.get(pos)));
        list.setOnItemLongClickListener((p, v, pos, id) -> { channelMenu(shown.get(pos)); return true; });
        controls.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        root.addView(controls, new LinearLayout.LayoutParams(-1, 0, 1));
        Insets.apply(root);
        setContentView(root);
        e.announcer = text -> root.announceForAccessibility(text);
    }

    private Button btn(String text, int desc, View.OnClickListener l) {
        Button b = new Button(this);
        b.setText(text);
        b.setContentDescription(getString(desc));
        b.setAllCaps(false);
        b.setOnClickListener(l);
        return b;
    }

    @Override protected void onStart() {
        super.onStart();
        e.addListener(this);
        e.attachVideo(video);
        e.connect();
        onEngineChanged();
    }

    @Override protected void onStop() {
        e.detachVideo(video);
        e.removeListener(this);
        super.onStop();
    }

    @Override protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        e.connect(); // USB_DEVICE_ATTACHED
    }

    @Override public void onEngineChanged() {
        // keep the screen on while watching
        boolean watching = e.playState == Engine.PlayState.PLAYING || e.playState == Engine.PlayState.TUNING || e.recordingPath != null;
        if (watching) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        String st = "";
        switch (e.deviceState) {
            case NONE: st = getString(R.string.no_device); break;
            case PERMISSION: st = getString(R.string.permission); break;
            case CONNECTING: st = getString(R.string.tuning); break;
            case BUSY: st = getString(R.string.no_device) + " (" + e.deviceError + ")"; break;
            case UNSUPPORTED: st = getString(R.string.unsupported); break;
            case LOST: st = getString(R.string.lost); break;
            case READY:
                if (e.channels.isEmpty()) st = getString(R.string.no_channels);
                else switch (e.playState) {
                    case TUNING: st = getString(R.string.tuning); break;
                    case NO_SIGNAL: st = e.signal.has ? getString(R.string.weak) : getString(R.string.no_signal); break;
                    case SCRAMBLED: st = getString(R.string.scrambled); break;
                    case PLAYING: Channel c = e.current(); st = c != null && c.isRadio() ? "📻 " + c.name : ""; break;
                    default: st = "";
                }
        }
        status.setText(st);
        status.setVisibility(st.isEmpty() ? View.GONE : View.VISIBLE);
        if (e.deviceState == Engine.DeviceState.UNSUPPORTED || e.deviceState == Engine.DeviceState.BUSY) {
            status.setOnClickListener(v -> showReport());
        } else status.setOnClickListener(null);

        Channel c = e.current();
        if (c != null) {
            EpgEvent[] nn = e.nowNext(c);
            StringBuilder t = new StringBuilder();
            int n = e.number(c);
            t.append(n > 0 ? n + ". " : "").append(c.name);
            if (nn[0] != null) {
                long left = Math.max(0, (nn[0].end() - System.currentTimeMillis() / 1000) / 60);
                t.append("\n").append(nn[0].timeRange()).append("  ").append(nn[0].title).append(" (").append(left).append(" ").append(getString(R.string.minutes)).append(")");
            }
            if (nn[1] != null) t.append("\n").append(getString(R.string.next_prog)).append(": ").append(nn[1].timeRange()).append("  ").append(nn[1].title);
            nowText.setText(t);
        } else nowText.setText("");
        signalText.setText(c != null ? e.signalText() : "");
        recBtn.setText(e.recordingPath == null ? getString(R.string.record) : getString(R.string.stop_record));
        recBtn.setContentDescription(recBtn.getText());
        refreshList();
    }

    private void refreshList() {
        List<String> rows = new ArrayList<>();
        shown.clear();
        for (Channel c : e.channels) {
            shown.add(c);
            StringBuilder s = new StringBuilder().append(e.number(c)).append(". ").append(c.name);
            if (c.isRadio()) s.append(", ").append(getString(R.string.radio));
            if (c.favorite) s.append(" ★");
            EpgEvent now = e.nowNext(c)[0];
            if (now != null) s.append("\n").append(getString(R.string.now)).append(": ").append(now.title);
            rows.add(s.toString());
        }
        String sig = String.join("|", rows) + "#" + e.currentId;
        if (sig.equals(lastListSig)) return;
        // don't rebuild while TalkBack focus is inside the list, unless the channel set changed
        if (list.hasFocus() && rows.size() == adapter.getCount() && !lastListSig.isEmpty() && sig.substring(sig.indexOf('#')).equals(lastListSig.substring(lastListSig.indexOf('#')))) return;
        lastListSig = sig;
        adapter.clear();
        adapter.addAll(rows);
        for (int i = 0; i < shown.size(); i++) if (shown.get(i).id().equals(e.currentId)) list.setItemChecked(i, true);
    }

    private void toggleFullscreen() {
        fullscreen = !fullscreen;
        controls.setVisibility(fullscreen ? View.GONE : View.VISIBLE);
        ViewGroup.LayoutParams lp = videoBox.getLayoutParams();
        lp.height = fullscreen ? ViewGroup.LayoutParams.MATCH_PARENT : getResources().getDisplayMetrics().widthPixels * 9 / 16;
        if (fullscreen) ((LinearLayout.LayoutParams) lp).weight = 1;
        videoBox.setLayoutParams(lp);
        getWindow().getDecorView().setSystemUiVisibility(fullscreen
            ? View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY : 0);
    }

    @Override public void onBackPressed() {
        if (fullscreen) toggleFullscreen(); else super.onBackPressed();
    }

    @Override public boolean onKeyDown(int code, KeyEvent ev) {
        // TV remotes / keyboards: channel keys and digits
        if (code == KeyEvent.KEYCODE_CHANNEL_UP || code == KeyEvent.KEYCODE_PAGE_UP) { e.previous(); return true; }
        if (code == KeyEvent.KEYCODE_CHANNEL_DOWN || code == KeyEvent.KEYCODE_PAGE_DOWN) { e.next(); return true; }
        if (code >= KeyEvent.KEYCODE_0 && code <= KeyEvent.KEYCODE_9) {
            typed += (char) ('0' + code - KeyEvent.KEYCODE_0);
            list.removeCallbacks(typedRun);
            list.postDelayed(typedRun, 1200);
            return true;
        }
        return super.onKeyDown(code, ev);
    }

    private void chooseAudio() {
        MediaPlayer.TrackDescription[] t = e.audioTracks();
        if (t == null || t.length == 0) return;
        String[] names = new String[t.length];
        int sel = 0;
        for (int i = 0; i < t.length; i++) { names[i] = t[i].name; if (t[i].id == e.audioTrack()) sel = i; }
        new AlertDialog.Builder(this).setTitle(R.string.audio)
            .setSingleChoiceItems(names, sel, (d, w) -> { e.setAudioTrack(t[w].id); d.dismiss(); }).show();
    }

    private void chooseSubs() {
        MediaPlayer.TrackDescription[] t = e.spuTracks();
        if (t == null || t.length == 0) return;
        String[] names = new String[t.length];
        int sel = 0;
        for (int i = 0; i < t.length; i++) { names[i] = t[i].id < 0 ? getString(R.string.off) : t[i].name; if (t[i].id == e.spuTrack()) sel = i; }
        new AlertDialog.Builder(this).setTitle(R.string.subtitles)
            .setSingleChoiceItems(names, sel, (d, w) -> { e.setSpuTrack(t[w].id); d.dismiss(); }).show();
    }

    private void channelMenu(Channel c) {
        String[] items = {getString(R.string.watch), getString(R.string.favorite), getString(R.string.rename), getString(R.string.move_up), getString(R.string.move_down), getString(R.string.delete)};
        new AlertDialog.Builder(this).setTitle(c.name).setItems(items, (d, w) -> {
            switch (w) {
                case 0: e.play(c); break;
                case 1: e.toggleFavorite(c); break;
                case 2: {
                    EditText t = new EditText(this);
                    t.setInputType(InputType.TYPE_CLASS_TEXT);
                    t.setText(c.name);
                    new AlertDialog.Builder(this).setTitle(R.string.rename).setView(t)
                        .setPositiveButton(R.string.save, (dd, ww) -> e.rename(c, t.getText().toString().trim()))
                        .setNegativeButton(R.string.cancel, null).show();
                    break;
                }
                case 3: e.move(c, -1); break;
                case 4: e.move(c, 1); break;
                case 5: e.delete(c); break;
            }
        }).show();
    }

    private void showInfo() {
        Channel c = e.current();
        if (c == null) return;
        SignalInfo s = e.signal;
        StringBuilder t = new StringBuilder();
        t.append(getString(R.string.frequency)).append(": ").append(c.mhz()).append(" MHz, ").append(c.bw / 1_000_000).append(" MHz\n");
        t.append(getString(R.string.boost_state)).append(": ").append(getString(e.boostedFreqs.contains(c.freq) ? R.string.on : R.string.off)).append('\n');
        t.append(getString(R.string.quality)).append(": ").append(s.has ? String.format(Locale.US, "%.1f dB", s.cnr) : "–").append('\n');
        t.append(getString(R.string.errors)).append(": ").append(s.errorPercent()).append(" %\n");
        t.append(getString(R.string.strength)).append(": ").append(s.strength).append(" %\n");
        t.append(getString(R.string.modulation)).append(": ").append(s.mod).append(' ').append(s.cr).append(' ').append(s.fft).append(" GI ").append(s.gi).append('\n');
        t.append(getString(R.string.service_id)).append(": ").append(c.sid).append(", ONID ").append(c.onid).append(", TSID ").append(c.tsid).append('\n');
        t.append(getString(R.string.provider)).append(": ").append(c.provider).append('\n');
        for (EpgEvent ev : e.nowNext(c)) {
            if (ev == null) continue;
            t.append('\n').append(ev.timeRange()).append("  ").append(ev.title).append('\n');
            if (!ev.text.isEmpty()) t.append(ev.text).append('\n');
        }
        new AlertDialog.Builder(this).setTitle(e.number(c) + ". " + c.name).setMessage(t).setPositiveButton(R.string.close, null).show();
    }

    void showReport() { showReport(this, e); }

    static void showReport(Activity a, Engine e) {
        e.deviceReport(text -> {
            ClipboardManager cm = (ClipboardManager) a.getSystemService(Context.CLIPBOARD_SERVICE);
            cm.setPrimaryClip(ClipData.newPlainText("RTL TV device report", text));
            e.say(a.getString(R.string.report_copied), false);
            TextView tv = new TextView(a);
            tv.setText(text);
            tv.setTextIsSelectable(true);
            tv.setTypeface(android.graphics.Typeface.MONOSPACE);
            tv.setPadding(dp(a, 12), dp(a, 12), dp(a, 12), dp(a, 12));
            android.widget.ScrollView sv = new android.widget.ScrollView(a);
            sv.addView(tv);
            new AlertDialog.Builder(a).setTitle(R.string.report_title).setView(sv)
                .setPositiveButton(R.string.share, (d, w) -> {
                    Intent i = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, text);
                    a.startActivity(Intent.createChooser(i, a.getString(R.string.share)));
                })
                .setNegativeButton(R.string.close, null).show();
        });
    }
}
