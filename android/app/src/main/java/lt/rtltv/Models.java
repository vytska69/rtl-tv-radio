package lt.rtltv;

import org.json.JSONException;
import org.json.JSONObject;

import java.text.DateFormat;
import java.util.Date;
import java.util.Locale;

final class Channel {
    int freq, bw, sid, onid, tsid, type, lcn = -1;
    String name = "", provider = "";
    boolean scrambled, hasVideo, hasAudio, favorite;

    String id() { return freq + "-" + sid; }
    String epgKey() { return onid + "-" + tsid + "-" + sid; }
    boolean isRadio() { return type == 0x02 || type == 0x0a || (!hasVideo && hasAudio && type == 0); }
    /** placeholder for a multiplex whose channels could not be read yet */
    boolean isWeakMux() { return sid == 0; }
    String mhz() { return String.format(Locale.US, "%.1f", freq / 1e6); }

    JSONObject toJson() throws JSONException {
        JSONObject o = new JSONObject();
        o.put("freq", freq).put("bw", bw).put("sid", sid).put("onid", onid).put("tsid", tsid).put("type", type)
         .put("lcn", lcn).put("name", name).put("provider", provider).put("scrambled", scrambled)
         .put("hasVideo", hasVideo).put("hasAudio", hasAudio).put("favorite", favorite);
        return o;
    }

    static Channel fromJson(JSONObject o) {
        Channel c = new Channel();
        c.freq = o.optInt("freq"); c.bw = o.optInt("bw"); c.sid = o.optInt("sid"); c.onid = o.optInt("onid");
        c.tsid = o.optInt("tsid"); c.type = o.optInt("type"); c.lcn = o.optInt("lcn", -1);
        c.name = o.optString("name"); c.provider = o.optString("provider"); c.scrambled = o.optBoolean("scrambled");
        c.hasVideo = o.optBoolean("hasVideo"); c.hasAudio = o.optBoolean("hasAudio"); c.favorite = o.optBoolean("favorite");
        return c;
    }
}

final class EpgEvent {
    String key, title, text;
    int eventId, duration, content, rating;
    long start; // unix seconds

    long end() { return start + duration; }
    boolean isOn(long now) { return start <= now && now < end(); }

    String timeRange() {
        DateFormat f = DateFormat.getTimeInstance(DateFormat.SHORT);
        return f.format(new Date(start * 1000)) + "–" + f.format(new Date(end() * 1000));
    }

    JSONObject toJson() throws JSONException {
        return new JSONObject().put("k", key).put("id", eventId).put("s", start).put("d", duration)
            .put("c", content).put("r", rating).put("t", title).put("x", text);
    }

    static EpgEvent fromJson(JSONObject o) {
        EpgEvent e = new EpgEvent();
        e.key = o.optString("k"); e.eventId = o.optInt("id"); e.start = o.optLong("s"); e.duration = o.optInt("d");
        e.content = o.optInt("c", -1); e.rating = o.optInt("r"); e.title = o.optString("t"); e.text = o.optString("x");
        return e;
    }

    static String genre(int content, boolean lt) {
        if (content < 0) return "";
        String[] en = {"", "Movie/Drama", "News/Current affairs", "Show/Game show", "Sports", "Children's/Youth", "Music/Ballet/Dance",
                "Arts/Culture", "Social/Political/Economics", "Education/Science", "Leisure/Hobbies", "Special"};
        String[] l = {"", "Filmas / drama", "Žinios / aktualijos", "Pramogų laida", "Sportas", "Vaikams / jaunimui", "Muzika / baletas / šokis",
                "Menas / kultūra", "Visuomenė / politika / ekonomika", "Švietimas / mokslas", "Laisvalaikis / pomėgiai", "Kita"};
        int g = content >> 4;
        return g > 0 && g < en.length ? (lt ? l[g] : en[g]) : "";
    }
}

final class SignalInfo {
    boolean locked, has;
    int strength;
    double cnr, per = 1;
    long packets;
    String mod = "", cr = "", gi = "", fft = "";

    int errorPercent() { return (int) Math.round(per * 100); }

    static SignalInfo parse(String json) {
        SignalInfo s = new SignalInfo();
        try {
            JSONObject o = new JSONObject(json);
            s.locked = o.optDouble("locked") > 0; s.has = o.optDouble("has") > 0; s.strength = (int) o.optDouble("strength");
            s.cnr = o.optDouble("cnr"); s.per = o.optDouble("per"); s.mod = o.optString("mod"); s.cr = o.optString("cr");
            s.gi = o.optString("gi"); s.fft = o.optString("fft");
            s.packets = (long) o.optDouble("packets", 0);
        } catch (JSONException ignored) { }
        return s;
    }
}
