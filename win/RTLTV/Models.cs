using System.Globalization;
using System.Text.Json.Serialization;

namespace RTLTV;

public class Channel
{
    public uint Freq { get; set; }
    public uint Bw { get; set; }
    public ushort Sid { get; set; }
    public ushort Onid { get; set; }
    public ushort Tsid { get; set; }
    public string Name { get; set; } = "";
    public string Provider { get; set; } = "";
    public int Type { get; set; }
    public int Lcn { get; set; } = -1;
    public bool Scrambled { get; set; }
    public bool HasVideo { get; set; }
    public bool HasAudio { get; set; }
    public bool Favorite { get; set; }

    [JsonIgnore] public string Id => $"{Freq}-{Sid}";
    [JsonIgnore] public string EpgKey => $"{Onid}-{Tsid}-{Sid}";
    [JsonIgnore] public bool IsRadio => Type == 0x02 || Type == 0x0a || (!HasVideo && HasAudio && Type == 0);
    [JsonIgnore] public string Mhz => (Freq / 1e6).ToString("0.0", CultureInfo.InvariantCulture);
    /// placeholder for a multiplex whose channels could not be read yet
    [JsonIgnore] public bool IsWeakMux => Sid == 0;

    public static Channel WeakMux(uint freq, uint bw, double cnr) => new()
    {
        Freq = freq, Bw = bw, Sid = 0, Type = -1,
        Name = L10n.F("{0} MHz – multiplex (signal too weak, {0} dB)", (freq / 1e6).ToString("0.0", CultureInfo.InvariantCulture), cnr.ToString("0", CultureInfo.InvariantCulture))
    };
}

public class EpgEvent
{
    public string Key { get; set; } = "";
    public ushort EventId { get; set; }
    public DateTime Start { get; set; }
    public int Duration { get; set; }
    public string Title { get; set; } = "";
    public string Text { get; set; } = "";
    public int Content { get; set; } = -1;
    public int Rating { get; set; }

    [JsonIgnore] public DateTime End => Start.AddSeconds(Duration);
    public bool IsOn(DateTime d) => Start <= d && d < End;
    [JsonIgnore] public string TimeRange => $"{Start.ToLocalTime():HH:mm}–{End.ToLocalTime():HH:mm}";
    [JsonIgnore] public string Genre => Util.GenreName(Content) ?? "";
    public override string ToString()
    {
        var s = $"{TimeRange}  {Title}";
        if (IsOn(DateTime.UtcNow)) s += $" ({L10n.T("Now")})";
        if (!string.IsNullOrEmpty(Genre)) s += $", {Genre}";
        return s;
    }
}

/// A programme picked in the TV guide to be recorded at its time (times in UTC).
public class ScheduledRecording
{
    public string ChannelId { get; set; } = "";
    public string EpgKey { get; set; } = "";
    public ushort EventId { get; set; }
    public string Title { get; set; } = "";
    public DateTime Start { get; set; }
    public DateTime End { get; set; }
    [JsonIgnore] public string Id => $"{ChannelId}-{EventId}-{new DateTimeOffset(DateTime.SpecifyKind(Start, DateTimeKind.Utc)).ToUnixTimeSeconds()}";
    public bool IsDue(DateTime utc) => Start <= utc && utc < End;
    [JsonIgnore] public bool IsPast => End < DateTime.UtcNow;
    public override string ToString() => $"{Start.ToLocalTime():ddd HH:mm}–{End.ToLocalTime():HH:mm}  {Title}";
}

public class SignalInfo
{
    public bool Locked, HasSignal;
    public int Strength;
    public double Cnr, Per = 1;
    public string Modulation = "", CodeRate = "", Guard = "", Fft = "";
    public uint Freq, Bw;

    public int ErrorPercent => (int)Math.Round(Per * 100);
    public string Verdict
    {
        get
        {
            if (!HasSignal) return L10n.T("No signal");
            if (ErrorPercent == 0 && Locked) return L10n.T("Good");
            if (ErrorPercent < 20 && Locked) return L10n.T("Almost");
            return L10n.T("Too weak");
        }
    }
    public int Bars => !HasSignal ? 0 : (!Locked || ErrorPercent > 20) ? 1 : ErrorPercent > 0 ? 2 : Cnr >= 26 ? 4 : 3;
    public string Summary => HasSignal
        ? $"{L10n.T("Quality")} {Cnr.ToString("0.0", CultureInfo.InvariantCulture)} dB, {L10n.T("Errors")} {ErrorPercent} %, {L10n.T("Strength")} {Strength} %. {Verdict}"
        : L10n.T("No signal");
}

public class TrackInfo
{
    public int Index, Kind, Channels;
    public string Codec = "", Lang = "";
    public bool AudioDescription;

    public string Label
    {
        get
        {
            var s = string.IsNullOrEmpty(Lang) ? $"{L10n.T("Track")} {Index}" : Util.LanguageName(Lang);
            if (AudioDescription) s += " – " + L10n.T("Audio description");
            if (Kind == 2) s += $" ({Codec.ToUpperInvariant()}{(Channels > 2 ? $" {Channels}ch" : "")})";
            return s;
        }
    }
    public override string ToString() => Label;
}

public enum ScanRegion { Europe, Australia, Custom }

public record ScanStep(string Label, uint Freq, uint Bw)
{
    public bool IsChannel => !Label.Contains('.');
    public string Mhz => (Freq / 1e6).ToString("0.0", CultureInfo.InvariantCulture);
    public string Place => IsChannel ? L10n.F("Channel {0}", Label) + $", {Mhz} MHz" : $"{Mhz} MHz";
}

public static class Util
{
    public static List<ScanStep> ScanPlan(ScanRegion region, bool vhf, bool uhf, double from = 0, double to = 0, double step = 0, int bwMHz = 8)
    {
        var o = new List<ScanStep>();
        switch (region)
        {
            case ScanRegion.Europe:
                if (vhf) for (int ch = 5; ch <= 12; ch++) o.Add(new($"{ch}", (uint)(177_500_000 + (ch - 5) * 7_000_000), 7_000_000));
                if (uhf) for (int ch = 21; ch <= 69; ch++) o.Add(new($"{ch}", (uint)(474_000_000 + (ch - 21) * 8_000_000), 8_000_000));
                break;
            case ScanRegion.Australia:
                if (vhf) for (int ch = 6; ch <= 12; ch++) o.Add(new($"{ch}", (uint)(177_500_000 + (ch - 6) * 7_000_000), 7_000_000));
                if (uhf) for (int ch = 28; ch <= 51; ch++) o.Add(new($"{ch}", (uint)(529_500_000 + (ch - 28) * 7_000_000), 7_000_000));
                break;
            case ScanRegion.Custom:
                if (step <= 0 || to < from) break;
                for (double f = from; f <= to + 0.0001; f += step)
                    o.Add(new(f.ToString("0.0##", CultureInfo.InvariantCulture), (uint)Math.Round(f * 1e6), (uint)(bwMHz * 1_000_000)));
                break;
        }
        return o;
    }

    public static string? GenreName(int content) => content < 0 ? null : (content >> 4) switch
    {
        1 => L10n.T("Movie/Drama"),
        2 => L10n.T("News/Current affairs"),
        3 => L10n.T("Show/Game show"),
        4 => L10n.T("Sports"),
        5 => L10n.T("Children's/Youth"),
        6 => L10n.T("Music/Ballet/Dance"),
        7 => L10n.T("Arts/Culture"),
        8 => L10n.T("Social/Political/Economics"),
        9 => L10n.T("Education/Science"),
        10 => L10n.T("Leisure/Hobbies"),
        11 => L10n.T("Special"),
        _ => null
    };

    static readonly Dictionary<string, string> Iso = new()
    {
        ["lit"] = "lt", ["eng"] = "en", ["rus"] = "ru", ["pol"] = "pl", ["lav"] = "lv", ["est"] = "et", ["ger"] = "de", ["deu"] = "de",
        ["fre"] = "fr", ["fra"] = "fr", ["ukr"] = "uk", ["bel"] = "be", ["spa"] = "es", ["ita"] = "it", ["swe"] = "sv", ["fin"] = "fi",
        ["nor"] = "no", ["dan"] = "da", ["dut"] = "nl", ["nld"] = "nl",
    };

    public static string LanguageName(string code)
    {
        if (Iso.TryGetValue(code.ToLowerInvariant(), out var two))
        {
            try
            {
                var ci = new CultureInfo(two);
                var ui = L10n.IsLithuanian ? new CultureInfo("lt") : CultureInfo.InvariantCulture;
                var name = ci.DisplayName;
                return char.ToUpper(name[0], ui) + name[1..];
            }
            catch { }
        }
        return code;
    }
}
