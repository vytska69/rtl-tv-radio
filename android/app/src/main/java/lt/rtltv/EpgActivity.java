package lt.rtltv;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.Spinner;
import android.widget.TextView;

import java.text.DateFormat;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.Date;
import java.util.List;

import static lt.rtltv.MainActivity.dp;

/** TV guide: by channel and day, or now on all channels. */
public class EpgActivity extends Activity implements Engine.Listener {
    private Engine e;
    private Spinner mode, channel, day;
    private ListView list;
    private ArrayAdapter<String> adapter;
    private final List<Object> rows = new ArrayList<>();
    private TextView progress;
    private Button grab;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        e = Engine.get();
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(this, 10), dp(this, 10), dp(this, 10), dp(this, 10));
        mode = new Spinner(this);
        mode.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item,
            new String[]{getString(R.string.guide), getString(R.string.now_all)}));
        root.addView(mode);
        channel = new Spinner(this);
        List<String> names = new ArrayList<>();
        int sel = 0;
        for (int i = 0; i < e.channels.size(); i++) {
            names.add((i + 1) + ". " + e.channels.get(i).name);
            if (e.channels.get(i).id().equals(e.currentId)) sel = i;
        }
        channel.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, names));
        channel.setContentDescription(getString(R.string.channels));
        if (!names.isEmpty()) channel.setSelection(sel);
        root.addView(channel);
        day = new Spinner(this);
        List<String> days = new ArrayList<>();
        DateFormat df = DateFormat.getDateInstance(DateFormat.FULL);
        for (int i = 0; i < 8; i++) {
            Calendar c = Calendar.getInstance();
            c.add(Calendar.DAY_OF_YEAR, i);
            days.add(i == 0 ? getString(R.string.today) : i == 1 ? getString(R.string.tomorrow) : df.format(c.getTime()));
        }
        day.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, days));
        root.addView(day);
        LinearLayout r = new LinearLayout(this);
        grab = new Button(this);
        grab.setAllCaps(false);
        grab.setOnClickListener(v -> { if (e.epgGrabbing) e.cancelLongTask(); else e.grabEpg(); });
        r.addView(grab);
        progress = new TextView(this);
        r.addView(progress);
        root.addView(r);
        list = new ListView(this);
        adapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, new ArrayList<>());
        list.setAdapter(adapter);
        list.setOnItemClickListener((p, v, pos, id) -> open(rows.get(pos)));
        root.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        Insets.apply(root);
        setContentView(root);
        AdapterView.OnItemSelectedListener l = new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) { refresh(); }
            @Override public void onNothingSelected(AdapterView<?> p) { }
        };
        mode.setOnItemSelectedListener(l);
        channel.setOnItemSelectedListener(l);
        day.setOnItemSelectedListener(l);
    }

    @Override protected void onStart() { super.onStart(); e.addListener(this); refresh(); }
    @Override protected void onStop() { e.removeListener(this); super.onStop(); }

    @Override public void onEngineChanged() {
        grab.setText(e.epgGrabbing ? getString(R.string.stop) : getString(R.string.update_guide));
        progress.setText(e.epgProgress);
        if (!list.hasFocus()) refresh();
    }

    private void refresh() {
        boolean all = mode.getSelectedItemPosition() == 1;
        channel.setVisibility(all ? View.GONE : View.VISIBLE);
        day.setVisibility(all ? View.GONE : View.VISIBLE);
        rows.clear();
        List<String> texts = new ArrayList<>();
        long now = System.currentTimeMillis() / 1000;
        boolean lt = Engine.isLt();
        if (all) {
            for (Channel c : e.channels) {
                EpgEvent[] nn = e.nowNext(c);
                String t = e.number(c) + ". " + c.name + ": " + (nn[0] != null ? nn[0].timeRange() + " " + nn[0].title : "–");
                if (nn[1] != null) t += "\n" + getString(R.string.next_prog) + ": " + nn[1].timeRange() + " " + nn[1].title;
                rows.add(c);
                texts.add(t);
            }
        } else if (!e.channels.isEmpty() && channel.getSelectedItemPosition() >= 0) {
            Channel c = e.channels.get(channel.getSelectedItemPosition());
            Calendar cal = Calendar.getInstance();
            cal.set(Calendar.HOUR_OF_DAY, 0); cal.set(Calendar.MINUTE, 0); cal.set(Calendar.SECOND, 0); cal.set(Calendar.MILLISECOND, 0);
            cal.add(Calendar.DAY_OF_YEAR, Math.max(0, day.getSelectedItemPosition()));
            for (EpgEvent ev : e.eventsFor(c, cal.getTimeInMillis())) {
                String g = EpgEvent.genre(ev.content, lt);
                rows.add(ev);
                texts.add(ev.timeRange() + "  " + ev.title + (ev.isOn(now) ? " (" + getString(R.string.now) + ")" : "") + (g.isEmpty() ? "" : "\n" + g));
            }
        }
        if (texts.isEmpty()) texts.add(getString(R.string.no_epg));
        adapter.clear();
        adapter.addAll(texts);
    }

    private void open(Object o) {
        if (o instanceof Channel) { e.play((Channel) o); finish(); return; }
        if (!(o instanceof EpgEvent)) return;
        EpgEvent ev = (EpgEvent) o;
        String g = EpgEvent.genre(ev.content, Engine.isLt());
        String msg = DateFormat.getDateTimeInstance(DateFormat.FULL, DateFormat.SHORT).format(new Date(ev.start * 1000))
            + " (" + ev.duration / 60 + " " + getString(R.string.minutes) + ")" + (g.isEmpty() ? "" : "\n" + g)
            + (ev.rating > 0 ? "\n" + ev.rating + "+" : "") + (ev.text.isEmpty() ? "" : "\n\n" + ev.text);
        AlertDialog.Builder bld = new AlertDialog.Builder(this).setTitle(ev.title).setMessage(msg).setNegativeButton(R.string.close, null);
        long nowS = System.currentTimeMillis() / 1000;
        if (!e.channels.isEmpty() && channel.getSelectedItemPosition() >= 0) {
            Channel c = e.channels.get(channel.getSelectedItemPosition());
            if (ev.isOn(nowS)) bld.setPositiveButton(R.string.watch, (d, w) -> { e.play(c); finish(); });
            if (ev.end() > nowS) {
                boolean sched = e.isScheduled(ev, c);
                bld.setNeutralButton(sched ? R.string.cancel_recording : R.string.record_programme,
                    (d, w) -> { if (sched) e.cancelScheduled(ev, c); else e.scheduleRecording(ev, c); });
            }
        }
        bld.show();
    }
}
