using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

namespace RTLTV;

// ------------------------------------------------------------------ scan
public sealed class ScanWindow : Window
{
    readonly Engine e;
    readonly VideoHost preview = new() { Width = 320, Height = 180 };
    readonly TextBlock dialLabel = new() { FontSize = 15, HorizontalAlignment = HorizontalAlignment.Center };
    readonly TextBlock dialFreq = new() { FontSize = 34, FontWeight = FontWeights.SemiBold, HorizontalAlignment = HorizontalAlignment.Center };
    readonly Border dial = new() { Focusable = true, Padding = new Thickness(10), Margin = new Thickness(6), BorderThickness = new Thickness(2), CornerRadius = new CornerRadius(8) };
    readonly TextBlock signal = new() { Margin = new Thickness(4), FontSize = 14, TextWrapping = TextWrapping.Wrap };
    readonly TextBlock message = new() { Margin = new Thickness(4), TextWrapping = TextWrapping.Wrap };
    readonly ListBox services = new() { MinHeight = 120, Margin = new Thickness(4) };
    readonly ProgressBar progress = new() { Height = 16, Margin = new Thickness(4), Maximum = 1 };
    readonly ListBox log = new() { MinHeight = 220, Margin = new Thickness(4) };
    readonly Button startBtn;

    public ScanWindow(Engine engine)
    {
        e = engine;
        Title = L10n.T("Channel scan");
        Width = 760; Height = 780;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var tabs = new TabControl();

        // ---- automatic
        var auto = new StackPanel { Margin = new Thickness(8) };
        var region = new ComboBox();
        region.Items.Add(L10n.T("Europe")); region.Items.Add(L10n.T("Australia")); region.Items.Add(L10n.T("Custom range"));
        region.SelectedIndex = (int)e.S.Region;
        auto.Children.Add(Ui.Labeled(L10n.T("Region"), region));
        var uhf = Ui.Check(L10n.T("UHF (channels 21–69)"), e.S.ScanUhf, v => e.S.ScanUhf = v);
        var vhf = Ui.Check(L10n.T("VHF band III (channels 5–12)"), e.S.ScanVhf, v => e.S.ScanVhf = v);
        var from = new TextBox { Text = e.S.ScanFrom.ToString(CultureInfo.InvariantCulture) };
        var to = new TextBox { Text = e.S.ScanTo.ToString(CultureInfo.InvariantCulture) };
        var step = new TextBox { Text = e.S.ScanStepMhz.ToString(CultureInfo.InvariantCulture) };
        var bw = new ComboBox { ItemsSource = new[] { "6 MHz", "7 MHz", "8 MHz" }, SelectedIndex = Math.Clamp(e.S.ScanBw - 6, 0, 2) };
        var custom = new StackPanel();
        custom.Children.Add(Ui.Labeled(L10n.T("From (MHz)"), from));
        custom.Children.Add(Ui.Labeled(L10n.T("To (MHz)"), to));
        custom.Children.Add(Ui.Labeled(L10n.T("Step (MHz)"), step));
        custom.Children.Add(Ui.Labeled(L10n.T("Bandwidth"), bw));
        void RegionUi()
        {
            bool c = region.SelectedIndex == 2;
            custom.Visibility = c ? Visibility.Visible : Visibility.Collapsed;
            uhf.Visibility = vhf.Visibility = c ? Visibility.Collapsed : Visibility.Visible;
            uhf.Content = region.SelectedIndex == 1 ? L10n.T("UHF (channels 28–51)") : L10n.T("UHF (channels 21–69)");
            vhf.Content = region.SelectedIndex == 1 ? L10n.T("VHF (channels 6–12)") : L10n.T("VHF band III (channels 5–12)");
        }
        region.SelectionChanged += (_, _) => { e.S.Region = (ScanRegion)region.SelectedIndex; RegionUi(); };
        RegionUi();
        auto.Children.Add(uhf); auto.Children.Add(vhf); auto.Children.Add(custom);
        auto.Children.Add(Ui.Check(L10n.T("Keep channels on frequencies that are not found"), e.S.ScanKeep, v => e.S.ScanKeep = v));
        startBtn = Ui.Btn(L10n.T("Start scan"), () =>
        {
            if (e.Scanning) { e.CancelScan(); return; }
            double D(TextBox t, double d) => double.TryParse(t.Text.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out var v) ? v : d;
            e.S.ScanFrom = D(from, 474); e.S.ScanTo = D(to, 858); e.S.ScanStepMhz = D(step, 8); e.S.ScanBw = bw.SelectedIndex + 6;
            e.SaveSettings();
            e.AutoScan(Util.ScanPlan(e.S.Region, e.S.ScanVhf, e.S.ScanUhf, e.S.ScanFrom, e.S.ScanTo, e.S.ScanStepMhz, e.S.ScanBw), e.S.ScanKeep);
        });
        startBtn.IsDefault = true;
        auto.Children.Add(Ui.Row(startBtn));
        AutomationProperties.SetName(progress, L10n.T("Channel scan"));
        auto.Children.Add(progress);
        AutomationProperties.SetName(log, L10n.T("Channel scan"));
        log.ItemsSource = e.ScanLog;
        auto.Children.Add(log);
        tabs.Items.Add(new TabItem { Header = L10n.T("Automatic"), Content = new ScrollViewer { Content = auto } });

        // ---- manual, radio style
        var man = new StackPanel { Margin = new Thickness(8) };
        var band = new ComboBox { ItemsSource = new[] { "UHF", "VHF" }, SelectedIndex = e.S.TunerBand == "vhf" ? 1 : 0 };
        band.SelectionChanged += (_, _) => { e.S.TunerBand = band.SelectedIndex == 1 ? "vhf" : "uhf"; e.SaveSettings(); SetPlan(); e.TunerGo(e.TunerIndex); };
        man.Children.Add(Ui.Labeled(L10n.T("Band"), band));
        man.Children.Add(Ui.Check(L10n.T("Speak results"), e.TunerSpeak, v => e.TunerSpeak = v));
        var dialContent = new StackPanel();
        dialContent.Children.Add(dialLabel);
        dialContent.Children.Add(dialFreq);
        dial.Child = dialContent;
        dial.BorderBrush = SystemColors.ActiveBorderBrush;
        dial.GotKeyboardFocus += (_, _) => dial.BorderBrush = SystemColors.HighlightBrush;
        dial.LostKeyboardFocus += (_, _) => dial.BorderBrush = SystemColors.ActiveBorderBrush;
        AutomationProperties.SetName(dial, L10n.T("Tuner"));
        AutomationProperties.SetHelpText(dial, L10n.T("Left and right arrows change the frequency, with Option they seek.").Replace("Option", "Alt"));
        dial.KeyDown += (_, k) =>
        {
            bool alt = Keyboard.Modifiers.HasFlag(ModifierKeys.Alt) || k.Key == Key.System;
            var key = k.Key == Key.System ? k.SystemKey : k.Key;
            switch (key)
            {
                case Key.Left: if (alt) e.TunerSeek(-1); else e.TunerStepBy(-1); k.Handled = true; break;
                case Key.Right: if (alt) e.TunerSeek(1); else e.TunerStepBy(1); k.Handled = true; break;
                case Key.Up: e.TunerSeek(1); k.Handled = true; break;
                case Key.Down: e.TunerSeek(-1); k.Handled = true; break;
            }
        };
        dial.MouseDown += (_, _) => dial.Focus();
        var dialRow = new DockPanel { Margin = new Thickness(0, 6, 0, 6) };
        var left = Ui.Row(Ui.Btn("⏮", () => e.TunerSeek(-1), L10n.T("Seek down")), Ui.Btn("◀", () => e.TunerStepBy(-1), L10n.T("Previous frequency")));
        var right = Ui.Row(Ui.Btn("▶", () => e.TunerStepBy(1), L10n.T("Next frequency")), Ui.Btn("⏭", () => e.TunerSeek(1), L10n.T("Seek up")));
        DockPanel.SetDock(left, Dock.Left); DockPanel.SetDock(right, Dock.Right);
        dialRow.Children.Add(left); dialRow.Children.Add(right); dialRow.Children.Add(dial);
        man.Children.Add(dialRow);
        man.Children.Add(Ui.Label(L10n.T("⌘← ⌘→ change the frequency, ⌥⌘← ⌥⌘→ seek the next broadcast.").Replace("⌥⌘", "Ctrl+Alt+").Replace("⌘", "Ctrl+"), 11));
        man.Children.Add(signal);
        var mid = new DockPanel();
        var pv = new Border { Background = Brushes.Black, Child = preview, Margin = new Thickness(4), VerticalAlignment = VerticalAlignment.Top };
        AutomationProperties.SetName(pv, L10n.T("Preview"));
        DockPanel.SetDock(pv, Dock.Left);
        mid.Children.Add(pv);
        var svc = new StackPanel();
        svc.Children.Add(message);
        AutomationProperties.SetLiveSetting(message, AutomationLiveSetting.Polite);
        services.ItemsSource = e.ManualServices;
        services.DisplayMemberPath = nameof(Channel.Name);
        AutomationProperties.SetName(services, L10n.T("Channels"));
        services.MouseDoubleClick += (_, _) => { if (services.SelectedItem is Channel c) e.Preview(c); };
        services.KeyDown += (_, k) => { if (k.Key == Key.Enter && services.SelectedItem is Channel c) { e.Preview(c); k.Handled = true; } };
        svc.Children.Add(services);
        svc.Children.Add(Ui.Row(
            Ui.Btn(L10n.T("Watch"), () => { if (services.SelectedItem is Channel c) e.Preview(c); }),
            Ui.Btn(L10n.T("Save"), () => { if (services.SelectedItem is Channel c) { e.SaveChannel(c); e.Say(L10n.T("Saved") + ": " + c.Name); } }),
            Ui.Btn(L10n.T("Save all"), () => { foreach (var c in e.ManualServices.ToList()) e.SaveChannel(c); e.Say(L10n.T("Saved")); })));
        mid.Children.Add(svc);
        man.Children.Add(mid);
        man.Children.Add(Ui.Check(L10n.T("Speak signal quality (for aiming the antenna)"), false, v => e.SpeakSignal = v));
        var exact = new StackPanel();
        var freq = new TextBox { Text = "474", Width = 100 };
        var ebw = new ComboBox { ItemsSource = new[] { "6 MHz", "7 MHz", "8 MHz" }, SelectedIndex = 2 };
        exact.Children.Add(Ui.Labeled(L10n.T("Frequency (MHz)"), freq));
        exact.Children.Add(Ui.Labeled(L10n.T("Bandwidth"), ebw));
        exact.Children.Add(Ui.Row(Ui.Btn(L10n.T("Tune"), () =>
        {
            if (double.TryParse(freq.Text.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out var f)) e.TunerExact(f, ebw.SelectedIndex + 6);
        })));
        man.Children.Add(new Expander { Header = L10n.T("Exact frequency"), Content = exact, Margin = new Thickness(0, 6, 0, 0) });
        var manTab = new TabItem { Header = L10n.T("Manual"), Content = new ScrollViewer { Content = man } };
        tabs.Items.Add(manTab);

        var close = Ui.Btn(L10n.T("Close"), Close);
        close.IsCancel = true;
        var dock = new DockPanel();
        var bottom = Ui.Row(close);
        bottom.HorizontalAlignment = HorizontalAlignment.Right;
        DockPanel.SetDock(bottom, Dock.Bottom);
        dock.Children.Add(bottom);
        dock.Children.Add(tabs);
        Content = dock;

        Ui.Bind(this, Key.Left, ModifierKeys.Control, () => e.TunerStepBy(-1));
        Ui.Bind(this, Key.Right, ModifierKeys.Control, () => e.TunerStepBy(1));
        Ui.Bind(this, Key.Left, ModifierKeys.Control | ModifierKeys.Alt, () => e.TunerSeek(-1));
        Ui.Bind(this, Key.Right, ModifierKeys.Control | ModifierKeys.Alt, () => e.TunerSeek(1));

        tabs.SelectionChanged += (_, a) =>
        {
            if (a.Source != tabs) return;
            if (tabs.SelectedItem == manTab) { SetPlan(); dial.Focus(); }
            else e.TunerStop();
        };
        preview.Created += h => { if (IsLoaded) e.PreviewHwnd = h; };
        Loaded += (_, _) => { e.PreviewHwnd = preview.Hwnd; UpdateDial(); UpdateScan(); };
        e.PropertyChanged += OnChanged;
        Closed += (_, _) =>
        {
            e.PropertyChanged -= OnChanged;
            e.SpeakSignal = false;
            e.TunerStop();
            e.PreviewHwnd = IntPtr.Zero;
            if (e.Scanning) e.CancelScan();
            e.SaveSettings();
            if (e.CurrentId == null || !e.Channels.Any(c => c.Id == e.CurrentId))
            {
                if (e.Channels.Count > 0) e.Play(e.Channels[0]); else e.StopPlayback();
            }
        };
    }

    void SetPlan()
    {
        var r = e.S.Region == ScanRegion.Custom ? ScanRegion.Europe : e.S.Region;
        e.SetTunerPlan(Util.ScanPlan(r, e.S.TunerBand == "vhf", e.S.TunerBand != "vhf"));
        UpdateDial();
    }

    void OnChanged(object? s, PropertyChangedEventArgs a)
    {
        switch (a.PropertyName)
        {
            case nameof(Engine.TunerIndex): case nameof(Engine.TunerPlan): case nameof(Engine.TunerSeeking): UpdateDial(); break;
            case nameof(Engine.Signal): signal.Text = e.Signal.Summary + (e.Signal.HasSignal ? $"   {e.Signal.Modulation} {e.Signal.CodeRate} {e.Signal.Fft} GI {e.Signal.Guard}" : ""); break;
            case nameof(Engine.ManualMessage): message.Text = e.ManualMessage; break;
            case nameof(Engine.Scanning): case nameof(Engine.ScanProgress): UpdateScan(); break;
        }
    }

    void UpdateDial()
    {
        var st = e.TunerStep;
        dialLabel.Text = st == null ? "" : st.IsChannel ? L10n.F("Channel {0}", st.Label) : " ";
        dialFreq.Text = st == null ? "" : $"{st.Mhz} MHz{(e.TunerSeeking ? " …" : "")}";
        AutomationProperties.SetName(dial, L10n.T("Tuner") + (st == null ? "" : ": " + st.Place));
    }

    void UpdateScan()
    {
        progress.Value = e.ScanProgress;
        startBtn.Content = e.Scanning ? L10n.T("Stop") : L10n.T("Start scan");
    }
}

// ------------------------------------------------------------------ EPG
public sealed class EpgWindow : Window
{
    readonly Engine e;
    readonly ListBox channels = new() { Margin = new Thickness(4) };
    readonly ComboBox mode = new() { Margin = new Thickness(4) };
    readonly ComboBox day = new() { Margin = new Thickness(4) };
    readonly ListBox events = new() { Margin = new Thickness(4) };
    readonly TextBox detail = Ui.ReadOnlyText();
    readonly TextBlock progress = new() { Margin = new Thickness(6), VerticalAlignment = VerticalAlignment.Center };
    readonly Button grabBtn;
    readonly Button recordBtn;

    public EpgWindow(Engine engine)
    {
        e = engine;
        Title = L10n.T("TV Guide");
        Width = 1050; Height = 700;
        detail.FontFamily = new FontFamily("Segoe UI");
        detail.FontSize = 14;
        AutomationProperties.SetName(detail, L10n.T("Program"));
        mode.Items.Add(L10n.T("By channel")); mode.Items.Add(L10n.T("Now on all channels"));
        mode.SelectedIndex = 0;
        AutomationProperties.SetName(mode, L10n.T("TV Guide"));
        for (int i = 0; i < 8; i++)
        {
            var d = DateTime.Today.AddDays(i);
            day.Items.Add(i == 0 ? L10n.T("Today") : i == 1 ? L10n.T("Tomorrow")
                : d.ToString("dddd, MMM d", L10n.IsLithuanian ? new CultureInfo("lt-LT") : CultureInfo.CurrentUICulture));
        }
        day.SelectedIndex = 0;
        AutomationProperties.SetName(day, L10n.T("Today"));
        AutomationProperties.SetName(channels, L10n.T("Channels"));
        AutomationProperties.SetName(events, L10n.T("TV Guide"));
        grabBtn = Ui.Btn(L10n.T("Update guide for all channels"), () => { if (e.EpgGrabbing) e.CancelLongTask(); else e.GrabEpg(); });

        channels.ItemsSource = e.Channels.Select(c => new ChannelRow { Ch = c, Text = $"{e.Number(c)}. {c.Name}" }).ToList();
        channels.SelectedItem = (channels.ItemsSource as List<ChannelRow>)!.FirstOrDefault(r => r.Ch.Id == e.CurrentId)
                                ?? (channels.ItemsSource as List<ChannelRow>)!.FirstOrDefault();
        channels.SelectionChanged += (_, _) => Refresh();
        mode.SelectionChanged += (_, _) => Refresh();
        day.SelectionChanged += (_, _) => Refresh();
        events.SelectionChanged += (_, _) => ShowDetail();
        events.KeyDown += (_, k) => { if (k.Key == Key.Enter) WatchSelected(); };
        events.MouseDoubleClick += (_, _) => WatchSelected();

        var top = Ui.Row(mode, day, grabBtn, progress);
        DockPanel.SetDock(top, Dock.Top);
        var grid = new Grid();
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(230) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1.2, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        Grid.SetColumn(channels, 0); Grid.SetColumn(events, 1);
        var right = new DockPanel();
        recordBtn = Ui.Btn(L10n.T("Record this programme"), ToggleSchedule);
        var watch = Ui.Row(Ui.Btn(L10n.T("Watch"), WatchSelected), recordBtn);
        DockPanel.SetDock(watch, Dock.Bottom);
        right.Children.Add(watch);
        right.Children.Add(detail);
        Grid.SetColumn(right, 2);
        grid.Children.Add(channels); grid.Children.Add(events); grid.Children.Add(right);
        var dock = new DockPanel();
        dock.Children.Add(top);
        dock.Children.Add(grid);
        Content = dock;

        e.EpgChanged += Refresh;
        e.ScheduledChanged += ShowDetail;
        e.PropertyChanged += OnChanged;
        Closed += (_, _) => { e.EpgChanged -= Refresh; e.ScheduledChanged -= ShowDetail; e.PropertyChanged -= OnChanged; };
        Loaded += (_, _) => { Refresh(); events.Focus(); };
    }

    void OnChanged(object? s, PropertyChangedEventArgs a)
    {
        if (a.PropertyName is nameof(Engine.EpgGrabbing) or nameof(Engine.EpgProgress))
        {
            progress.Text = e.EpgProgress;
            grabBtn.Content = e.EpgGrabbing ? L10n.T("Stop") : L10n.T("Update guide for all channels");
        }
    }

    sealed class NowRow
    {
        public required Channel Ch { get; init; }
        public required string Text { get; init; }
        public EpgEvent? Now { get; init; }
        public override string ToString() => Text;
    }

    void Refresh()
    {
        bool all = mode.SelectedIndex == 1;
        channels.IsEnabled = day.IsEnabled = !all;
        if (all)
        {
            events.ItemsSource = e.Channels.Select(c =>
            {
                var nn = e.NowNext(c);
                var t = $"{e.Number(c)}. {c.Name}: " + (nn.now != null ? $"{nn.now.TimeRange} {nn.now.Title}" : "–")
                        + (nn.next != null ? $"; {L10n.T("Next")} {nn.next.Start.ToLocalTime():HH:mm} {nn.next.Title}" : "");
                return new NowRow { Ch = c, Text = t, Now = nn.now };
            }).ToList();
        }
        else if (channels.SelectedItem is ChannelRow r)
        {
            var list = e.EventsFor(r.Ch, DateTime.Today.AddDays(Math.Max(0, day.SelectedIndex)));
            events.ItemsSource = list.Count > 0 ? list : new List<object> { L10n.T("No programme information") };
            if (day.SelectedIndex == 0) events.SelectedItem = list.FirstOrDefault(x => x.IsOn(DateTime.UtcNow));
        }
        ShowDetail();
    }

    void ShowDetail()
    {
        EpgEvent? ev = events.SelectedItem as EpgEvent ?? (events.SelectedItem as NowRow)?.Now;
        var evCh = SelectedChannel();
        bool canRec = ev != null && evCh != null && ev.End > DateTime.UtcNow;
        recordBtn.IsEnabled = canRec;
        bool sched = canRec && e.IsScheduled(ev!, evCh!);
        recordBtn.Content = sched ? L10n.T("Cancel recording") : L10n.T("Record this programme");
        if (ev == null) { detail.Text = ""; return; }
        var lines = new List<string>
        {
            ev.Title,
            $"{ev.Start.ToLocalTime():dddd, yyyy-MM-dd HH:mm} – {ev.End.ToLocalTime():HH:mm} ({ev.Duration / 60} {L10n.T("minutes")})"
        };
        if (ev.Genre.Length > 0) lines.Add(ev.Genre);
        if (ev.Rating > 0) lines.Add(L10n.F("Age {0}+", ev.Rating));
        if (sched) lines.Add(L10n.F("Scheduled: {0}", L10n.T("Record this programme")));
        if (ev.Text.Length > 0) lines.Add("\n" + ev.Text);
        detail.Text = string.Join("\n", lines);
    }

    Channel? SelectedChannel() => events.SelectedItem is NowRow nr ? nr.Ch : (channels.SelectedItem as ChannelRow)?.Ch;

    void ToggleSchedule()
    {
        EpgEvent? ev = events.SelectedItem as EpgEvent ?? (events.SelectedItem as NowRow)?.Now;
        var ch = SelectedChannel();
        if (ev == null || ch == null || ev.End <= DateTime.UtcNow) return;
        if (e.IsScheduled(ev, ch)) e.CancelScheduled(ev, ch); else e.ScheduleRecording(ev, ch);
        ShowDetail();
    }

    void WatchSelected()
    {
        if (events.SelectedItem is NowRow nr) e.Play(nr.Ch);
        else if (channels.SelectedItem is ChannelRow r) e.Play(r.Ch);
    }
}

// ------------------------------------------------------------------ settings
public sealed class SettingsWindow : Window
{
    public SettingsWindow(Engine e)
    {
        Title = L10n.T("Settings");
        Width = 620; SizeToContent = SizeToContent.Height;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var p = new StackPanel { Margin = new Thickness(12) };

        p.Children.Add(Ui.Label(L10n.T("General"), 15, true));
        var lang = new ComboBox { ItemsSource = new[] { L10n.T("System"), "English", "Lietuvių" } };
        lang.SelectedIndex = e.S.Language switch { "en" => 1, "lt" => 2, _ => 0 };
        lang.SelectionChanged += (_, _) => { e.S.Language = lang.SelectedIndex switch { 1 => "en", 2 => "lt", _ => "system" }; e.SaveSettings(); };
        p.Children.Add(Ui.Labeled(L10n.T("Language"), lang));
        p.Children.Add(Ui.Check(L10n.T("Announce channel changes with VoiceOver").Replace("VoiceOver", "NVDA / JAWS / Narrator"), e.S.Announce, v => { e.S.Announce = v; e.SaveSettings(); }));
        p.Children.Add(Ui.Check(L10n.T("Start with the last watched channel"), e.S.StartLast, v => { e.S.StartLast = v; e.SaveSettings(); }));
        var al = new TextBox { Text = e.S.AudioLanguage };
        al.LostFocus += (_, _) => { e.S.AudioLanguage = al.Text.Trim(); e.SaveSettings(); };
        p.Children.Add(Ui.Labeled(L10n.T("Preferred audio language (ISO 639-2, e.g. lit, eng)"), al));
        p.Children.Add(Ui.Check(L10n.T("Show subtitles by default"), e.S.SubtitlesDefault, v => { e.S.SubtitlesDefault = v; e.SaveSettings(); }));
        p.Children.Add(Ui.Check(L10n.T("Deinterlace (smoother motion)"), e.S.Deinterlace, e.SetDeinterlace));
        var rec = new TextBox { Text = e.RecordingsFolder, IsReadOnly = true };
        var recRow = new DockPanel();
        var choose = Ui.Btn(L10n.T("Choose…"), () =>
        {
            var d = new Microsoft.Win32.OpenFolderDialog();
            if (d.ShowDialog() == true) { e.S.RecordingsPath = d.FolderName; rec.Text = d.FolderName; e.SaveSettings(); }
        });
        DockPanel.SetDock(choose, Dock.Right);
        recRow.Children.Add(choose);
        recRow.Children.Add(Ui.Labeled(L10n.T("Recordings folder"), rec));
        p.Children.Add(recRow);

        p.Children.Add(Ui.Label(L10n.T("Receiver"), 15, true));
        var dev = new ComboBox { ItemsSource = e.Devices.Count > 0 ? e.Devices : new List<string> { "–" }, SelectedIndex = Math.Min(e.S.DeviceIndex, Math.Max(0, e.Devices.Count - 1)) };
        dev.SelectionChanged += (_, _) => { e.S.DeviceIndex = Math.Max(0, dev.SelectedIndex); e.SaveSettings(); };
        p.Children.Add(Ui.Labeled(L10n.T("Device"), dev));
        p.Children.Add(Ui.Row(Ui.Btn(L10n.T("Reconnect"), e.OpenDevice), Ui.Btn(L10n.T("Install driver"), e.InstallDriver),
            Ui.Btn(L10n.T("Copy device report"), () => new ReportWindow(e) { Owner = this }.ShowDialog())));
        p.Children.Add(Ui.Label(L10n.T("Send this report so support for your receiver can be added."), 11));
        var gain = new Slider { Minimum = 0, Maximum = 49.6, Value = e.S.GainDb, SmallChange = 1, LargeChange = 5, Width = 260, IsEnabled = !e.S.GainAuto };
        var gainText = new TextBlock { Text = $"{e.S.GainDb:0.0} dB", Margin = new Thickness(6, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
        p.Children.Add(Ui.Check(L10n.T("Boost weak channels automatically"), e.S.AutoBoost, v => { e.S.AutoBoost = v; e.SaveSettings(); }));
        p.Children.Add(Ui.Check(L10n.T("Automatic gain"), e.S.GainAuto, v => { e.S.GainAuto = v; gain.IsEnabled = !v; e.ApplyGain(); }));
        gain.ValueChanged += (_, a) => { e.S.GainDb = Math.Round(a.NewValue, 1); gainText.Text = $"{e.S.GainDb:0.0} dB"; e.ApplyGain(); };
        AutomationProperties.SetName(gain, L10n.T("Gain"));
        p.Children.Add(Ui.Row(Ui.Label(L10n.T("Gain")), gain, gainText));
        p.Children.Add(Ui.Check(L10n.T("Antenna power (bias-tee, 4.5 V)"), e.S.BiasTee, v => { e.S.BiasTee = v; e.ApplyBias(); }));
        p.Children.Add(Ui.Label(L10n.T("Only for active antennas or amplifiers. Never with a DC-shorted antenna."), 11));
        var ppmBox = new TextBox { Text = e.Ppm.ToString(CultureInfo.InvariantCulture), Width = 70 };
        AutomationProperties.SetName(ppmBox, L10n.T("Frequency correction (ppm)"));
        void applyPpm() { if (int.TryParse(ppmBox.Text.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out var v)) e.SetPpm(v); ppmBox.Text = e.Ppm.ToString(CultureInfo.InvariantCulture); }
        ppmBox.LostFocus += (_, _) => applyPpm();
        ppmBox.KeyDown += (_, k) => { if (k.Key == Key.Enter) applyPpm(); };
        var minus = Ui.Btn("−", () => { e.SetPpm(e.Ppm - 1); ppmBox.Text = e.Ppm.ToString(CultureInfo.InvariantCulture); });
        AutomationProperties.SetName(minus, L10n.T("Decrease"));
        var plus = Ui.Btn("+", () => { e.SetPpm(e.Ppm + 1); ppmBox.Text = e.Ppm.ToString(CultureInfo.InvariantCulture); });
        AutomationProperties.SetName(plus, L10n.T("Increase"));
        var calProgress = new TextBlock { Margin = new Thickness(6, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
        var calBtn = Ui.Btn(e.Calibrating ? L10n.T("Cancel") : L10n.T("Calibrate"), () => { if (e.Calibrating) e.CancelCalibrate(); else e.CalibratePpm(); });
        calBtn.IsEnabled = e.Current != null;
        PropertyChangedEventHandler onCal = (_, a) =>
        {
            if (a.PropertyName is nameof(Engine.Calibrating) or nameof(Engine.CalibrateProgress) or nameof(Engine.Ppm))
            {
                calBtn.Content = e.Calibrating ? L10n.T("Cancel") : L10n.T("Calibrate");
                calProgress.Text = e.Calibrating ? $"{e.CalibrateProgress} %" : "";
                if (!ppmBox.IsKeyboardFocused) ppmBox.Text = e.Ppm.ToString(CultureInfo.InvariantCulture);
            }
        };
        e.PropertyChanged += onCal;
        Closed += (_, _) => e.PropertyChanged -= onCal;
        p.Children.Add(Ui.Row(Ui.Label(L10n.T("Frequency correction (ppm)")), minus, ppmBox, plus, calBtn, calProgress));
        p.Children.Add(Ui.Label(L10n.T("Corrects the dongle's crystal error. Tune to a strong channel, then Calibrate. On a TCXO receiver (e.g. RTL-SDR Blog V4) this is usually near zero."), 11));
        var close = Ui.Btn(L10n.T("Close"), Close);
        close.IsCancel = true;
        var r = Ui.Row(close);
        r.HorizontalAlignment = HorizontalAlignment.Right;
        p.Children.Add(r);
        Content = new ScrollViewer { Content = p, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
    }
}

// ------------------------------------------------------------------ info
public sealed class InfoWindow : Window
{
    public InfoWindow(Engine e)
    {
        Title = L10n.T("Channel info");
        Width = 560; Height = 520;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var ch = e.Current!;
        var s = e.Signal;
        var lines = new List<string>
        {
            $"{e.Number(ch)}. {ch.Name}",
            $"{L10n.T("Frequency")}: {ch.Mhz} MHz, {ch.Bw / 1_000_000} MHz",
            $"{L10n.T("Signal boost")}: {(e.BoostedFreqs.Contains(ch.Freq) ? L10n.T("On") : L10n.T("Off"))}",
            $"{L10n.T("Quality")}: {(s.HasSignal ? s.Cnr.ToString("0.0", CultureInfo.InvariantCulture) + " dB" : "–")}",
            $"{L10n.T("Errors")}: {s.ErrorPercent} %",
            $"{L10n.T("Strength")}: {s.Strength} %",
            $"{L10n.T("Modulation")}: {s.Modulation}, {L10n.T("Code rate")}: {s.CodeRate}, {L10n.T("Guard interval")}: {s.Guard}, {L10n.T("Mode")}: {s.Fft}",
            $"{L10n.T("Service ID")}: {ch.Sid}, {L10n.T("Network")}: ONID {ch.Onid}, TSID {ch.Tsid}",
            $"{L10n.T("Provider")}: {ch.Provider}",
        };
        if (e.VideoInfo.Length > 0) lines.Add($"{L10n.T("Video")}: {e.VideoInfo}");
        if (e.Tracks.FirstOrDefault(t => t.Index == e.AudioIndex) is { } a) lines.Add($"{L10n.T("Audio")}: {a.Label}");
        var nn = e.NowNext(ch);
        foreach (var ev in new[] { nn.now, nn.next })
        {
            if (ev == null) continue;
            lines.Add("");
            lines.Add($"{(ev.IsOn(DateTime.UtcNow) ? L10n.T("Now") : L10n.T("Next"))}: {ev.TimeRange} {ev.Title}");
            if (ev.Text.Length > 0) lines.Add(ev.Text);
        }
        var tb = Ui.ReadOnlyText(string.Join("\n", lines));
        tb.FontFamily = new FontFamily("Segoe UI");
        tb.FontSize = 14;
        AutomationProperties.SetName(tb, L10n.T("Channel info"));
        var close = Ui.Btn(L10n.T("Close"), Close);
        close.IsCancel = true;
        var dock = new DockPanel { Margin = new Thickness(10) };
        var r = Ui.Row(close);
        r.HorizontalAlignment = HorizontalAlignment.Right;
        DockPanel.SetDock(r, Dock.Bottom);
        dock.Children.Add(r);
        dock.Children.Add(tb);
        Content = dock;
        Loaded += (_, _) => tb.Focus();
    }
}

// ------------------------------------------------------------------ device report
public sealed class ReportWindow : Window
{
    public ReportWindow(Engine e)
    {
        Title = L10n.T("Device report");
        Width = 820; Height = 620;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var tb = Ui.ReadOnlyText(L10n.T("Creating report…"));
        tb.HorizontalScrollBarVisibility = ScrollBarVisibility.Auto;
        tb.TextWrapping = TextWrapping.NoWrap;
        AutomationProperties.SetName(tb, L10n.T("Device report"));
        var info = Ui.Label(L10n.T("The report has been copied to the clipboard. Paste it into an e-mail or a GitHub issue so support for your receiver can be added."));
        var copy = Ui.Btn(L10n.T("Copy again"), () => { try { Clipboard.SetText(tb.Text); } catch { } });
        var save = Ui.Btn(L10n.T("Save…"), () =>
        {
            var d = new Microsoft.Win32.SaveFileDialog { FileName = "rtltv-device-report.txt", Filter = "Text|*.txt" };
            if (d.ShowDialog() == true) File.WriteAllText(d.FileName, tb.Text);
        });
        var close = Ui.Btn(L10n.T("Close"), Close);
        close.IsCancel = true;
        var dock = new DockPanel { Margin = new Thickness(10) };
        DockPanel.SetDock(info, Dock.Top);
        var r = Ui.Row(copy, save, close);
        r.HorizontalAlignment = HorizontalAlignment.Right;
        DockPanel.SetDock(r, Dock.Bottom);
        dock.Children.Add(info);
        dock.Children.Add(r);
        dock.Children.Add(tb);
        Content = dock;
        Loaded += (_, _) => e.MakeDeviceReport(text => { tb.Text = text; tb.Focus(); });
    }
}

/// Read-only text with Copy / Save / Close (driver installation log).
public sealed class TextWindow : Window
{
    public TextWindow(string title, string text)
    {
        Title = title;
        Width = 820; Height = 620;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var tb = Ui.ReadOnlyText(text);
        tb.HorizontalScrollBarVisibility = ScrollBarVisibility.Auto;
        tb.TextWrapping = TextWrapping.NoWrap;
        AutomationProperties.SetName(tb, title);
        var info = Ui.Label(L10n.T("The log has been copied to the clipboard. Paste it into a message so the problem can be found."));
        var copy = Ui.Btn(L10n.T("Copy again"), () => { try { Clipboard.SetText(tb.Text); } catch { } });
        var save = Ui.Btn(L10n.T("Save…"), () =>
        {
            var d = new Microsoft.Win32.SaveFileDialog { FileName = "rtltv-driver-install.txt", Filter = "Text|*.txt" };
            if (d.ShowDialog() == true) File.WriteAllText(d.FileName, tb.Text);
        });
        var close = Ui.Btn(L10n.T("Close"), Close);
        close.IsCancel = true;
        var dock = new DockPanel { Margin = new Thickness(10) };
        DockPanel.SetDock(info, Dock.Top);
        var r = Ui.Row(copy, save, close);
        r.HorizontalAlignment = HorizontalAlignment.Right;
        DockPanel.SetDock(r, Dock.Bottom);
        dock.Children.Add(info);
        dock.Children.Add(r);
        dock.Children.Add(tb);
        Content = dock;
        Loaded += (_, _) => { tb.Focus(); tb.CaretIndex = 0; };
    }
}
