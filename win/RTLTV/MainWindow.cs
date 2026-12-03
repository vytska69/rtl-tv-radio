using System.ComponentModel;
using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;

namespace RTLTV;

public static class Program
{
    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    static extern bool SetDllDirectory(string path);

    [STAThread]
    public static void Main()
    {
        // single-file build: native DLLs are unpacked next to AppContext.BaseDirectory; let their dependencies resolve there
        SetDllDirectory(AppContext.BaseDirectory);
        var app = new Application { ShutdownMode = ShutdownMode.OnMainWindowClose };
        app.Run(new MainWindow());
    }
}

public sealed class MainWindow : Window
{
    readonly Engine engine = new();
    readonly ComboBox filter = new() { Margin = new Thickness(4) };
    readonly TextBox search = new() { Margin = new Thickness(4) };
    readonly ListBox list = new() { Margin = new Thickness(4) };
    readonly VideoHost video = new();
    readonly Grid videoArea = new() { Background = Brushes.Black };
    readonly StackPanel statusPanel = new() { VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Center, MaxWidth = 520 };
    readonly TextBlock nowText = new() { Margin = new Thickness(6, 2, 6, 2), FontSize = 14, TextTrimming = TextTrimming.CharacterEllipsis };
    readonly TextBlock signalText = new() { Margin = new Thickness(6, 2, 6, 2), VerticalAlignment = VerticalAlignment.Center };
    readonly Slider volume = new() { Minimum = 0, Maximum = 1, Width = 110, VerticalAlignment = VerticalAlignment.Center, SmallChange = 0.05, LargeChange = 0.1 };
    readonly Button muteBtn, recBtn;
    readonly ComboBox audioBox = new() { MinWidth = 150, Margin = new Thickness(3) };
    readonly ComboBox subBox = new() { MinWidth = 120, Margin = new Thickness(3) };
    string typed = "";
    readonly DispatcherTimer typedTimer = new() { Interval = TimeSpan.FromMilliseconds(1200) };
    bool updatingList, updatingTracks;
    WindowState prevState;
    WindowStyle prevStyle;
    readonly Grid root = new();
    readonly ColumnDefinition sideCol = new() { Width = new GridLength(280) };
    readonly DockPanel bottomBar = new();
    readonly Menu menu = new();

    public MainWindow()
    {
        Title = L10n.T("RTL TV");
        Width = 1200; Height = 720;
        MinWidth = 800; MinHeight = 500;
        try { Icon = System.Windows.Media.Imaging.BitmapFrame.Create(new Uri(System.IO.Path.Combine(AppContext.BaseDirectory, "app.ico"))); } catch { }

        engine.Announce += t => Ui.Announce(this, t);
        engine.PropertyChanged += OnEngineChanged;
        engine.ShowText += (t, s) => new TextWindow(t, s) { Owner = this }.ShowDialog();
        engine.Channels.CollectionChanged += (_, _) => RefreshList();
        engine.EpgChanged += () => { if (!list.IsKeyboardFocusWithin) RefreshList(); UpdateNow(); };

        // Menu
        menu.Items.Add(Ui.Menu(L10n.T("File"),
            Ui.Item(L10n.T("Scan for channels"), OpenScan, "Ctrl+K"),
            Ui.Item(L10n.T("TV guide"), OpenEpg, "Ctrl+G"),
            Ui.Item(L10n.T("Settings"), OpenSettings, "Ctrl+,"),
            Ui.Item(L10n.T("Copy device report"), OpenReport),
            Ui.Item(L10n.T("Install driver"), engine.InstallDriver),
            Ui.Item(L10n.T("Driver installation log"), engine.ShowDriverLog),
            new Separator(),
            Ui.Item(L10n.T("Quit"), Close, "Alt+F4")));
        menu.Items.Add(Ui.Menu(L10n.T("Channel"),
            Ui.Item(L10n.T("Next channel"), engine.Next, "Ctrl+Down"),
            Ui.Item(L10n.T("Previous channel"), engine.Previous, "Ctrl+Up"),
            Ui.Item(L10n.T("Channel info"), OpenInfo, "Ctrl+I"),
            new Separator(),
            Ui.Item(L10n.T("Boost signal"), () => { if (engine.Boosting) engine.CancelBoost(); else engine.BoostSignal(); }, "Ctrl+B"),
            Ui.Item(L10n.T("Remove signal boost"), engine.ResetBoost)));
        menu.Items.Add(Ui.Menu(L10n.T("Playback"),
            Ui.Item(L10n.T("Record"), engine.ToggleRecording, "Ctrl+R"),
            Ui.Item(L10n.T("Mute"), () => engine.Muted = !engine.Muted, "Ctrl+M"),
            Ui.Item(L10n.T("Volume up"), () => engine.VolumeStep(0.1), "Ctrl+Alt+Up"),
            Ui.Item(L10n.T("Volume down"), () => engine.VolumeStep(-0.1), "Ctrl+Alt+Down"),
            Ui.Item(L10n.T("Fullscreen"), ToggleFullscreen, "F11")));
        DockPanel.SetDock(menu, Dock.Top);

        // Sidebar
        foreach (var f in new[] { "All", "TV", "Radio", "Favorites" }) filter.Items.Add(L10n.T(f));
        filter.SelectedIndex = 0;
        AutomationProperties.SetName(filter, L10n.T("Channels"));
        filter.SelectionChanged += (_, _) => RefreshList();
        AutomationProperties.SetName(search, L10n.T("Search channels"));
        search.TextChanged += (_, _) => RefreshList();
        AutomationProperties.SetName(list, L10n.T("Channels"));
        list.SelectionChanged += (_, _) =>
        {
            if (updatingList) return;
            if (list.SelectedItem is ChannelRow r && r.Ch.Id != engine.CurrentId) engine.Play(r.Ch);
        };
        list.ContextMenu = BuildContextMenu();
        var side = new DockPanel();
        var sideTop = new StackPanel();
        sideTop.Children.Add(filter);
        sideTop.Children.Add(new Label { Content = L10n.T("Search channels"), Target = search, Padding = new Thickness(4, 0, 4, 0) });
        sideTop.Children.Add(search);
        DockPanel.SetDock(sideTop, Dock.Top);
        side.Children.Add(sideTop);
        side.Children.Add(list);

        // Video area
        video.Created += h => engine.VideoHwnd = h;
        videoArea.Children.Add(video);
        videoArea.Children.Add(statusPanel);

        // Bottom bar
        muteBtn = Ui.Btn("🔊", () => engine.Muted = !engine.Muted, L10n.T("Mute"));
        recBtn = Ui.Btn("⏺", engine.ToggleRecording, L10n.T("Record"));
        volume.Value = engine.Volume;
        AutomationProperties.SetName(volume, L10n.T("Volume"));
        volume.ValueChanged += (_, e) => { if (Math.Abs(engine.Volume - e.NewValue) > 0.001) engine.Volume = e.NewValue; };
        AutomationProperties.SetName(audioBox, L10n.T("Audio track"));
        audioBox.SelectionChanged += (_, _) => { if (!updatingTracks && audioBox.SelectedItem is TrackInfo t) engine.SelectAudio(t.Index); };
        AutomationProperties.SetName(subBox, L10n.T("Subtitles"));
        subBox.SelectionChanged += (_, _) =>
        {
            if (updatingTracks) return;
            engine.SelectSubtitle(subBox.SelectedItem is TrackInfo t ? t.Index : -1);
        };
        var controls = Ui.Row(
            Ui.Btn("▲", engine.Previous, L10n.T("Previous channel")),
            Ui.Btn("▼", engine.Next, L10n.T("Next channel")),
            audioBox, subBox, recBtn, muteBtn, volume,
            Ui.Btn("ℹ", OpenInfo, L10n.T("Channel info")),
            Ui.Btn("📅", OpenEpg, L10n.T("TV guide")),
            Ui.Btn("📡", OpenScan, L10n.T("Scan for channels")),
            signalText);
        DockPanel.SetDock(controls, Dock.Right);
        bottomBar.Children.Add(controls);
        bottomBar.Children.Add(nowText);
        bottomBar.Background = SystemColors.ControlBrush;

        var right = new DockPanel();
        DockPanel.SetDock(bottomBar, Dock.Bottom);
        right.Children.Add(bottomBar);
        right.Children.Add(videoArea);

        root.ColumnDefinitions.Add(sideCol);
        root.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        root.ColumnDefinitions.Add(new ColumnDefinition());
        Grid.SetColumn(side, 0);
        var splitter = new GridSplitter { Width = 4, HorizontalAlignment = HorizontalAlignment.Stretch, IsTabStop = false };
        Grid.SetColumn(splitter, 1);
        Grid.SetColumn(right, 2);
        root.Children.Add(side);
        root.Children.Add(splitter);
        root.Children.Add(right);

        var dock = new DockPanel();
        dock.Children.Add(menu);
        dock.Children.Add(root);
        Content = dock;

        // Keyboard
        Ui.Bind(this, Key.Down, ModifierKeys.Control, engine.Next);
        Ui.Bind(this, Key.Up, ModifierKeys.Control, engine.Previous);
        Ui.Bind(this, Key.G, ModifierKeys.Control, OpenEpg);
        Ui.Bind(this, Key.I, ModifierKeys.Control, OpenInfo);
        Ui.Bind(this, Key.B, ModifierKeys.Control, () => { if (engine.Boosting) engine.CancelBoost(); else engine.BoostSignal(); });
        Ui.Bind(this, Key.R, ModifierKeys.Control, engine.ToggleRecording);
        Ui.Bind(this, Key.K, ModifierKeys.Control, OpenScan);
        Ui.Bind(this, Key.M, ModifierKeys.Control, () => engine.Muted = !engine.Muted);
        Ui.Bind(this, Key.OemComma, ModifierKeys.Control, OpenSettings);
        Ui.Bind(this, Key.Up, ModifierKeys.Control | ModifierKeys.Alt, () => engine.VolumeStep(0.1));
        Ui.Bind(this, Key.Down, ModifierKeys.Control | ModifierKeys.Alt, () => engine.VolumeStep(-0.1));
        Ui.Bind(this, Key.F11, ModifierKeys.None, ToggleFullscreen);
        Ui.Bind(this, Key.Escape, ModifierKeys.None, () => { if (WindowStyle == WindowStyle.None) ToggleFullscreen(); });
        PreviewKeyDown += (_, k) =>
        {
            var m = Keyboard.Modifiers;
            if (m == ModifierKeys.Control && k.Key == Key.Down) { engine.Next(); k.Handled = true; }
            else if (m == ModifierKeys.Control && k.Key == Key.Up) { engine.Previous(); k.Handled = true; }
            else if (m == (ModifierKeys.Control | ModifierKeys.Alt) && k.Key == Key.Up) { engine.VolumeStep(0.1); k.Handled = true; }
            else if (m == (ModifierKeys.Control | ModifierKeys.Alt) && k.Key == Key.Down) { engine.VolumeStep(-0.1); k.Handled = true; }
        };
        PreviewTextInput += (_, e) =>
        {
            if (e.Text.Length == 1 && char.IsDigit(e.Text[0]) && !(Keyboard.FocusedElement is TextBox))
            {
                typed += e.Text;
                typedTimer.Stop();
                typedTimer.Start();
                e.Handled = true;
            }
        };
        typedTimer.Tick += (_, _) =>
        {
            typedTimer.Stop();
            if (int.TryParse(typed, out var n)) engine.PlayNumber(n);
            typed = "";
        };

        Loaded += (_, _) => { engine.Start(); RefreshList(); UpdateStatus(); list.Focus(); };
        Closing += (_, _) => engine.Shutdown();
        var clock = new DispatcherTimer { Interval = TimeSpan.FromSeconds(15) };
        clock.Tick += (_, _) => UpdateNow();
        clock.Start();
    }

    ContextMenu BuildContextMenu()
    {
        var m = new ContextMenu();
        Channel? Sel() => (list.SelectedItem as ChannelRow)?.Ch;
        m.Items.Add(Ui.Item(L10n.T("Watch"), () => { if (Sel() is { } c) engine.Play(c); }));
        m.Items.Add(Ui.Item(L10n.T("Add to favorites") + " / " + L10n.T("Remove from favorites"), () => { if (Sel() is { } c) { engine.ToggleFavorite(c); RefreshList(); } }));
        m.Items.Add(Ui.Item(L10n.T("Rename…"), () =>
        {
            if (Sel() is not { } c) return;
            var name = Prompt.Ask(this, L10n.T("Rename channel"), c.Name);
            if (name != null) { engine.Rename(c, name); RefreshList(); }
        }));
        m.Items.Add(Ui.Item(L10n.T("Move up"), () => { if (Sel() is { } c) engine.Move(c, -1); }));
        m.Items.Add(Ui.Item(L10n.T("Move down"), () => { if (Sel() is { } c) engine.Move(c, 1); }));
        m.Items.Add(new Separator());
        m.Items.Add(Ui.Item(L10n.T("Delete"), () => { if (Sel() is { } c) engine.Delete(c); }));
        return m;
    }

    void RefreshList()
    {
        updatingList = true;
        var q = search.Text.Trim();
        var rows = new List<ChannelRow>();
        foreach (var c in engine.Channels)
        {
            bool ok = filter.SelectedIndex switch { 1 => !c.IsRadio, 2 => c.IsRadio, 3 => c.Favorite, _ => true };
            if (!ok || (q.Length > 0 && !c.Name.Contains(q, StringComparison.CurrentCultureIgnoreCase))) continue;
            var parts = new List<string> { $"{engine.Number(c)}. {c.Name}" };
            if (c.IsRadio) parts.Add(L10n.T("radio"));
            if (c.Favorite) parts.Add(L10n.T("favorite"));
            if (c.Scrambled) parts.Add(L10n.T("scrambled"));
            if (engine.NowNext(c).now is { } now) parts.Add($"{L10n.T("Now")}: {now.Title}");
            rows.Add(new ChannelRow { Ch = c, Text = string.Join(", ", parts) });
        }
        var selId = engine.CurrentId;
        if (list.ItemsSource is List<ChannelRow> old && old.Select(r => r.Text).SequenceEqual(rows.Select(r => r.Text)) && old.Select(r => r.Ch).SequenceEqual(rows.Select(r => r.Ch)))
        {
            updatingList = false;
            return;
        }
        list.ItemsSource = rows;
        list.SelectedItem = rows.FirstOrDefault(r => r.Ch.Id == selId);
        updatingList = false;
    }

    void OnEngineChanged(object? s, PropertyChangedEventArgs e)
    {
        switch (e.PropertyName)
        {
            case nameof(Engine.CurrentId):
                updatingList = true;
                if (list.ItemsSource is List<ChannelRow> rows)
                {
                    var r = rows.FirstOrDefault(x => x.Ch.Id == engine.CurrentId);
                    list.SelectedItem = r;
                    if (r != null) list.ScrollIntoView(r);
                }
                updatingList = false;
                UpdateNow(); UpdateStatus();
                Title = engine.Current is { } ch ? $"{ch.Name} – {L10n.T("RTL TV")}" : L10n.T("RTL TV");
                break;
            case nameof(Engine.PlayState):
            case nameof(Engine.DeviceState):
                UpdateStatus();
                break;
            case nameof(Engine.Signal):
                var sg = engine.Signal;
                signalText.Text = engine.CurrentId != null && sg.HasSignal ? $"{new string('▮', sg.Bars)}{new string('▯', 4 - sg.Bars)} {sg.Cnr.ToString("0", CultureInfo.InvariantCulture)} dB" : "";
                AutomationProperties.SetName(signalText, L10n.T("Signal") + ": " + sg.Summary);
                if (engine.PlayState == PlayState.NoSignal) UpdateStatus();
                break;
            case nameof(Engine.Tracks):
            case nameof(Engine.AudioIndex):
            case nameof(Engine.SubtitleIndex):
                UpdateTracks();
                break;
            case nameof(Engine.Muted):
                muteBtn.Content = engine.Muted ? "🔇" : "🔊";
                AutomationProperties.SetName(muteBtn, engine.Muted ? L10n.T("Unmute") : L10n.T("Mute"));
                break;
            case nameof(Engine.Volume):
                volume.Value = engine.Volume;
                break;
            case nameof(Engine.RecordingPath):
                recBtn.Content = engine.RecordingPath == null ? "⏺" : "⏹";
                recBtn.Foreground = engine.RecordingPath == null ? SystemColors.ControlTextBrush : Brushes.Red;
                AutomationProperties.SetName(recBtn, engine.RecordingPath == null ? L10n.T("Record") : L10n.T("Stop recording"));
                engine.Say(engine.RecordingPath == null ? L10n.T("Stop recording") : L10n.T("Recording"));
                break;
        }
    }

    void UpdateTracks()
    {
        updatingTracks = true;
        audioBox.ItemsSource = engine.Tracks.Where(t => t.Kind == 2).ToList();
        audioBox.SelectedItem = engine.Tracks.FirstOrDefault(t => t.Index == engine.AudioIndex);
        var subs = new List<object> { L10n.T("Off") };
        subs.AddRange(engine.Tracks.Where(t => t.Kind == 3));
        subBox.ItemsSource = subs;
        subBox.SelectedItem = (object?)engine.Tracks.FirstOrDefault(t => t.Kind == 3 && t.Index == engine.SubtitleIndex) ?? subs[0];
        audioBox.IsEnabled = engine.Tracks.Count(t => t.Kind == 2) > 1;
        subBox.IsEnabled = engine.Tracks.Any(t => t.Kind == 3);
        updatingTracks = false;
    }

    void UpdateNow()
    {
        if (engine.Current is not { } ch) { nowText.Text = ""; return; }
        var nn = engine.NowNext(ch);
        var t = $"{engine.Number(ch)}. {ch.Name}";
        if (nn.now is { } now)
        {
            var left = Math.Max(0, (int)(now.End - DateTime.UtcNow).TotalMinutes);
            t += $"   {now.TimeRange} {now.Title} ({L10n.F("{0} min left", left)})";
        }
        if (nn.next is { } next) t += $"   {L10n.T("Next")}: {next.Start.ToLocalTime():HH:mm} {next.Title}";
        nowText.Text = t;
        AutomationProperties.SetName(nowText, t);
    }

    string lastStatusKey = "";

    void UpdateStatus()
    {
        // rebuild only when the message really changes, so NVDA/JAWS focus is not lost every second
        var key = $"{engine.DeviceState}|{engine.PlayState}|{engine.Channels.Count == 0}|{engine.Signal.HasSignal}|{engine.Current?.Id}";
        if (key == lastStatusKey) return;
        var prev = lastStatusKey;
        lastStatusKey = key;
        if (prev.Length > 0 && engine.DeviceState == DeviceState.Ready)
        {
            if (engine.PlayState == PlayState.NoSignal) engine.Say(engine.Signal.HasSignal ? L10n.T("Signal too weak") : L10n.T("No signal"));
            else if (engine.PlayState == PlayState.Scrambled) engine.Say(L10n.T("Scrambled channel"));
        }
        statusPanel.Children.Clear();
        void Msg(string title, string text, params UIElement[] buttons)
        {
            statusPanel.Children.Add(new TextBlock { Text = title, Foreground = Brushes.White, FontSize = 22, FontWeight = FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center });
            if (text.Length > 0)
                statusPanel.Children.Add(new TextBlock { Text = text, Foreground = Brushes.LightGray, FontSize = 14, TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center, Margin = new Thickness(0, 8, 0, 8) });
            var row = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Center };
            foreach (var b in buttons) row.Children.Add(b);
            statusPanel.Children.Add(row);
        }
        bool showVideo = false;
        switch (engine.DeviceState)
        {
            case DeviceState.Connecting: Msg(L10n.T("Tuning…"), ""); break;
            case DeviceState.NoDevice:
                Msg(L10n.T("No RTL-SDR found"), L10n.T("Connect an RTL-SDR dongle (RTL2832U with R820T/R828D tuner, e.g. RTL-SDR Blog V3/V4) and press Retry.") + " "
                    + L10n.T("If it is connected, press Install driver, then unplug and reconnect the receiver. If it is still not found, copy the device report and send it."),
                    Ui.Btn(L10n.T("Retry"), engine.OpenDevice), Ui.Btn(L10n.T("Install driver"), engine.InstallDriver), Ui.Btn(L10n.T("Copy device report"), OpenReport));
                break;
            case DeviceState.DriverMissing:
                Msg(L10n.T("No USB driver for the receiver"),
                    L10n.T("Windows needs a USB driver to access the RTL-SDR. Install the signed UsbDk driver (one click, administrator permission needed) or install WinUSB with Zadig."),
                    Ui.Btn(L10n.T("Install driver"), engine.InstallDriver), Ui.Btn(L10n.T("Retry"), engine.OpenDevice), Ui.Btn(L10n.T("Copy device report"), OpenReport));
                break;
            case DeviceState.Busy:
                Msg(L10n.T("Receiver found, but it cannot be opened"),
                    L10n.T("Usually Windows' own TV driver holds it. Press Install driver, then unplug and reconnect the receiver. If another SDR program is open, close it."),
                    Ui.Btn(L10n.T("Install driver"), engine.InstallDriver), Ui.Btn(L10n.T("Retry"), engine.OpenDevice), Ui.Btn(L10n.T("Copy device report"), OpenReport));
                break;
            case DeviceState.Unsupported:
                Msg(L10n.T("Unsupported receiver"), L10n.T("This tuner is not supported. RTL2832U with R820T or R828D tuner is required.") + " " + L10n.T("Send this report so support for your receiver can be added."),
                    Ui.Btn(L10n.T("Copy device report"), OpenReport), Ui.Btn(L10n.T("Retry"), engine.OpenDevice));
                break;
            case DeviceState.Lost:
                Msg(L10n.T("The receiver was disconnected."), "", Ui.Btn(L10n.T("Retry"), engine.OpenDevice));
                break;
            case DeviceState.Ready:
                if (engine.Channels.Count == 0)
                    Msg(L10n.T("No channels yet"), L10n.T("Connect an antenna and scan for channels."), Ui.Btn(L10n.T("Scan for channels"), OpenScan));
                else switch (engine.PlayState)
                {
                    case PlayState.Tuning: showVideo = true; break;
                    case PlayState.NoSignal:
                        Msg(engine.Signal.HasSignal ? L10n.T("Signal too weak") : L10n.T("No signal"), L10n.T("The picture may break up. Try moving the antenna."));
                        break;
                    case PlayState.Scrambled:
                        Msg(L10n.T("Scrambled channel"), L10n.T("This channel is encrypted and cannot be played."));
                        break;
                    case PlayState.Playing:
                        if (engine.Current is { } ch && ch.IsRadio) Msg("📻 " + ch.Name, engine.NowNext(ch).now?.Title ?? "");
                        else showVideo = true;
                        break;
                    default: showVideo = true; break;
                }
                break;
        }
        // native child windows always paint over WPF content, so hide the video while a message shows
        video.Visibility = showVideo ? Visibility.Visible : Visibility.Hidden;
        statusPanel.Visibility = showVideo ? Visibility.Collapsed : Visibility.Visible;
    }

    void ToggleFullscreen()
    {
        if (WindowStyle != WindowStyle.None)
        {
            prevState = WindowState; prevStyle = WindowStyle;
            WindowStyle = WindowStyle.None; WindowState = WindowState.Maximized;
            sideCol.Width = new GridLength(0); bottomBar.Visibility = Visibility.Collapsed; menu.Visibility = Visibility.Collapsed;
        }
        else
        {
            WindowStyle = prevStyle; WindowState = prevState;
            sideCol.Width = new GridLength(280); bottomBar.Visibility = Visibility.Visible; menu.Visibility = Visibility.Visible;
        }
    }

    void OpenScan() => new ScanWindow(engine) { Owner = this }.ShowDialog();
    void OpenEpg() => new EpgWindow(engine) { Owner = this }.Show();
    void OpenSettings() => new SettingsWindow(engine) { Owner = this }.ShowDialog();
    void OpenInfo() { if (engine.Current != null) new InfoWindow(engine) { Owner = this }.ShowDialog(); }
    void OpenReport() => new ReportWindow(engine) { Owner = this }.ShowDialog();
}

/// Simple text prompt dialog.
public static class Prompt
{
    public static string? Ask(Window owner, string title, string value)
    {
        var w = new Window { Title = title, Owner = owner, Width = 380, SizeToContent = SizeToContent.Height, WindowStartupLocation = WindowStartupLocation.CenterOwner, ResizeMode = ResizeMode.NoResize };
        var tb = new TextBox { Text = value, Margin = new Thickness(8) };
        AutomationProperties.SetName(tb, title);
        string? result = null;
        var ok = Ui.Btn(L10n.T("Save"), () => { result = tb.Text; w.Close(); });
        ok.IsDefault = true;
        var cancel = Ui.Btn(L10n.T("Cancel"), w.Close);
        cancel.IsCancel = true;
        var p = new StackPanel();
        p.Children.Add(tb);
        p.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Children = { ok, cancel } });
        w.Content = p;
        w.Loaded += (_, _) => { tb.Focus(); tb.SelectAll(); };
        w.ShowDialog();
        return result;
    }
}
