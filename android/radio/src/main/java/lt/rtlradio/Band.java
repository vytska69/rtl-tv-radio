package lt.rtlradio;

import java.util.Arrays;
import java.util.Locale;

/** European band plan, frequency formatting/parsing and helpers (same rules as the macOS app). */
final class Band {
    static final String[] MODES = {"WFM", "NFM", "AM", "USB", "LSB", "CW"};
    static final int[][] BANDWIDTHS = {
        {236_000, 217_000, 200_000, 184_000, 168_000, 151_000, 133_000, 114_000, 97_000, 84_000, 72_000, 64_000, 56_000}, {6_250, 12_500, 25_000}, {3_000, 6_000, 9_000, 10_000},
        {1_800, 2_400, 2_700, 3_000}, {1_800, 2_400, 2_700, 3_000}, {250, 500, 1_000}};
    static final int[] DEFAULT_BW = {200_000, 12_500, 9_000, 2_700, 2_700, 500};

    static final class Entry {
        final double lo, hi; final String en, lt; final int mode;
        Entry(double lo, double hi, String en, String lt, int mode) { this.lo = lo; this.hi = hi; this.en = en; this.lt = lt; this.mode = mode; }
    }
    static final Entry[] PLAN = {
        new Entry(0.148, 0.284, "Long wave broadcast", "Ilgųjų bangų transliacijos", Native.AM),
        new Entry(0.526, 1.607, "Medium wave broadcast", "Vidutinių bangų transliacijos", Native.AM),
        new Entry(1.81, 2.0, "Amateur", "Radijo mėgėjai", Native.LSB),
        new Entry(3.5, 3.8, "Amateur", "Radijo mėgėjai", Native.LSB),
        new Entry(7.0, 7.2, "Amateur", "Radijo mėgėjai", Native.LSB),
        new Entry(10.1, 10.15, "Amateur", "Radijo mėgėjai", Native.CW),
        new Entry(14.0, 14.35, "Amateur", "Radijo mėgėjai", Native.USB),
        new Entry(18.068, 18.168, "Amateur", "Radijo mėgėjai", Native.USB),
        new Entry(21.0, 21.45, "Amateur", "Radijo mėgėjai", Native.USB),
        new Entry(24.89, 24.99, "Amateur", "Radijo mėgėjai", Native.USB),
        new Entry(28.0, 29.7, "Amateur", "Radijo mėgėjai", Native.USB),
        new Entry(2.3, 26.1, "Shortwave broadcast", "Trumpųjų bangų transliacijos", Native.AM),
        new Entry(26.965, 27.405, "Citizens band (CB)", "Piliečių diapazonas (CB)", Native.AM),
        new Entry(50, 52, "Amateur", "Radijo mėgėjai", Native.USB),
        new Entry(87.5, 108, "FM broadcast", "FM transliacijos", Native.WFM),
        new Entry(108, 117.975, "Aviation navigation (VOR/ILS)", "Aviacijos navigacija (VOR/ILS)", Native.AM),
        new Entry(117.975, 137, "Airband", "Aviacijos ryšys", Native.AM),
        new Entry(137, 138, "Weather satellites", "Orų palydovai", Native.NFM),
        new Entry(144, 146, "Amateur 2 m", "Radijo mėgėjai 2 m", Native.NFM),
        new Entry(156, 162.05, "Marine", "Jūrinis ryšys", Native.NFM),
        new Entry(174, 240, "Digital radio DAB / TV band III", "Skaitmeninis radijas DAB / TV III juosta", Native.WFM),
        new Entry(380, 400, "TETRA (digital, encrypted)", "TETRA (skaitmeninis, šifruotas)", Native.NFM),
        new Entry(430, 433.05, "Amateur 70 cm", "Radijo mėgėjai 70 cm", Native.NFM),
        new Entry(433.05, 434.79, "ISM devices (sensors, remotes)", "ISM įrenginiai (jutikliai, pulteliai)", Native.NFM),
        new Entry(434.79, 440, "Amateur 70 cm", "Radijo mėgėjai 70 cm", Native.NFM),
        new Entry(446.0, 446.2, "PMR446 walkie-talkies", "PMR446 racijos", Native.NFM),
        new Entry(470, 790, "TV / DVB-T", "Televizija / DVB-T", Native.WFM),
        new Entry(790, 862, "Mobile phones", "Mobilieji telefonai", Native.NFM),
        new Entry(863, 870, "ISM devices (sensors, remotes)", "ISM įrenginiai (jutikliai, pulteliai)", Native.NFM),
        new Entry(880, 960, "Mobile phones", "Mobilieji telefonai", Native.NFM),
        new Entry(1089, 1091, "Aircraft transponders (ADS-B)", "Lėktuvų atsakikliai (ADS-B)", Native.AM),
        new Entry(1164, 1300, "Satellite navigation", "Palydovinė navigacija", Native.NFM),
        new Entry(1525, 1559, "Satellite communication", "Palydovinis ryšys", Native.USB),
        new Entry(1559, 1610, "Satellite navigation", "Palydovinė navigacija", Native.NFM),
        new Entry(1690, 1710, "Weather satellites", "Orų palydovai", Native.NFM),
    };

    static boolean lt() { return "lt".equals(Locale.getDefault().getLanguage()); }

    static String bandName(double hz) {
        double mhz = hz / 1e6;
        for (Entry e : PLAN) if (mhz >= e.lo && mhz < e.hi) return lt() ? e.lt : e.en;
        return lt() ? "Nežinoma" : "Unknown";
    }
    static int bandMode(double hz) {
        double mhz = hz / 1e6;
        for (Entry e : PLAN) if (mhz >= e.lo && mhz < e.hi) return e.mode;
        return mhz < 30 ? Native.AM : Native.NFM;
    }
    /** RTL-SDR Blog V4 crystal (28.8 MHz) harmonics show up as narrow carriers */
    static boolean isSpur(double hz, double width) {
        double k = Math.rint(hz / 28_800_000);
        return k >= 1 && Math.abs(hz - k * 28_800_000) < 15_000 && width < 20_000;
    }
    static boolean isDigital(double hz) {
        double m = hz / 1e6;
        double[][] r = {{174, 240}, {380, 400}, {470, 790}, {790, 862}, {880, 960}, {1089, 1091}, {1164, 1300}, {1525, 1610}, {1690, 1710}};
        for (double[] x : r) if (m >= x[0] && m < x[1]) return true;
        return false;
    }
    static double raster(double hz) {
        double m = hz / 1e6;
        if (m >= 0.526 && m < 1.607) return 9_000;
        if (m >= 2.3 && m < 26.1) return 5_000;
        if (m >= 26.965 && m < 27.405) return 10_000;
        if (m >= 87.5 && m < 108) return 100_000;
        if (m >= 118 && m < 137) return 25_000.0 / 3;
        if (m >= 156 && m < 162.05) return 25_000;
        if (m >= 446 && m < 446.2) return 12_500;
        if (m >= 30) return 12_500;
        return 1_000;
    }
    static int stepFor(double hz, int mode) {
        if (mode == Native.WFM) return 100_000;
        if (hz < 1_800_000) return 9_000;
        if (hz < 30_000_000) return 5_000;
        return 12_500;
    }

    static String format(long hz) {
        if (hz < 30_000_000) {
            double k = hz / 1000.0;
            return k == Math.rint(k) ? String.format(Locale.US, "%.0f kHz", k) : String.format(Locale.US, "%.1f kHz", k);
        }
        String t = String.format(Locale.US, "%.4f", hz / 1e6);
        while (t.endsWith("0") && t.substring(t.indexOf('.') + 1).length() > 1) t = t.substring(0, t.length() - 1);
        return t + " MHz";
    }
    static String formatBw(int hz) {
        return hz >= 1000 ? (hz % 1000 == 0 ? (hz / 1000) + " kHz" : String.format(Locale.US, "%.1f kHz", hz / 1000.0)) : hz + " Hz";
    }

    /** unit: "auto", "Hz", "kHz", "MHz"; a unit typed into the text wins. Returns 0 when invalid. */
    static long parse(String s, String unit) {
        String t = s.toLowerCase(Locale.US).replace(" ", "").replace(',', '.');
        if (t.isEmpty()) return 0;
        double mult = 0;
        String[][] suf = {{"mhz", "1e6"}, {"khz", "1e3"}, {"hz", "1"}, {"m", "1e6"}, {"k", "1e3"}};
        for (String[] x : suf) if (t.endsWith(x[0])) { t = t.substring(0, t.length() - x[0].length()); mult = Double.parseDouble(x[1]); break; }
        double v;
        try { v = Double.parseDouble(t); } catch (NumberFormatException e) { return 0; }
        if (v <= 0) return 0;
        if (mult == 0 && !"auto".equals(unit)) mult = "MHz".equals(unit) ? 1e6 : "kHz".equals(unit) ? 1e3 : 1;
        if (mult == 0) {
            if (t.contains(".")) mult = 1e6;
            else if (v >= 100_000) mult = 1;
            else if (v >= 2000) mult = 1e3;
            else if ((v >= 150 && v < 300) || (v >= 500 && v < 1800)) mult = 1e3;
            else mult = 1e6;
        }
        double hz = v * mult;
        if (hz < 100_000 || hz > 1_800_000_000) return 0;
        return Math.round(hz);
    }

    /** noise floor: 25th percentile in a sliding window */
    static float[] floor(float[] b, int window) {
        float[] out = new float[b.length];
        int w = Math.max(16, window), i = 0;
        while (i < b.length) {
            int a = Math.max(0, i - w / 2), e = Math.min(b.length, i + w / 2);
            float[] s = Arrays.copyOfRange(b, a, e);
            Arrays.sort(s);
            float v = s[s.length / 4];
            int end = Math.min(b.length, i + Math.max(1, w / 8));
            for (int k = i; k < end; k++) out[k] = v;
            i = end;
        }
        return out;
    }

    static final String[] PTY_LT = {"Nėra", "Žinios", "Aktualijos", "Informacija", "Sportas", "Švietimas", "Drama", "Kultūra", "Mokslas",
        "Įvairi", "Pop muzika", "Roko muzika", "Lengva muzika", "Lengvoji klasika", "Klasikinė muzika", "Kita muzika",
        "Orai", "Finansai", "Vaikams", "Socialiniai reikalai", "Religija", "Telefoninė laida", "Kelionės",
        "Laisvalaikis", "Džiazas", "Kantri", "Nacionalinė muzika", "Senoji muzika", "Liaudies muzika",
        "Dokumentika", "Signalizacijos testas", "Pavojaus signalas"};
    static final String[] PTY_EN = {"None", "News", "Current affairs", "Information", "Sport", "Education", "Drama", "Culture", "Science",
        "Varied", "Pop music", "Rock music", "Easy listening", "Light classical", "Serious classical", "Other music",
        "Weather", "Finance", "Children's programmes", "Social affairs", "Religion", "Phone-in", "Travel",
        "Leisure", "Jazz music", "Country music", "National music", "Oldies music", "Folk music",
        "Documentary", "Alarm test", "Alarm"};
    /** international short-wave broadcast bands (MHz) */
    static boolean isShortwaveBroadcast(double mhz) {
        double[][] b = {{2.3, 2.495}, {3.2, 3.4}, {3.9, 4.0}, {4.75, 5.06}, {5.9, 6.2}, {7.2, 7.45}, {9.4, 9.9}, {11.6, 12.1},
                        {13.57, 13.87}, {15.1, 15.8}, {17.48, 17.9}, {18.9, 19.02}, {21.45, 21.85}, {25.67, 26.1}};
        for (double[] r : b) if (mhz >= r[0] && mhz <= r[1]) return true;
        return false;
    }
    static String pty(int p) { return p < 0 || p > 31 ? "" : (lt() ? PTY_LT[p] : PTY_EN[p]); }
}
