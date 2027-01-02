using System.Collections.Concurrent;
using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Windows;
using System.Windows.Threading;

namespace RTLTV;

public enum DeviceState { Connecting, Ready, NoDevice, Busy, Unsupported, Lost, DriverMissing }
public enum PlayState { Idle, Tuning, Playing, NoSignal, Scrambled }

public class Settings
{
    public string Language { get; set; } = "system";
    public int DeviceIndex { get; set; }
    public bool GainAuto { get; set; } = true;
    public double GainDb { get; set; } = 40.2;
    public bool BiasTee { get; set; }
    public bool Deinterlace { get; set; } = true;
    public bool SubtitlesDefault { get; set; }
    public string AudioLanguage { get; set; } = "";
    public bool Announce { get; set; } = true;
    public bool StartLast { get; set; } = true;
    public string RecordingsPath { get; set; } = "";
    public string LastChannel { get; set; } = "";
    public double Volume { get; set; } = 0.8;
    public ScanRegion Region { get; set; } = ScanRegion.Europe;
    public bool ScanVhf { get; set; }
    public bool ScanUhf { get; set; } = true;
    public bool ScanKeep { get; set; }
    public double ScanFrom { get; set; } = 474;
    public double ScanTo { get; set; } = 858;
    public double ScanStepMhz { get; set; } = 8;
    public int ScanBw { get; set; } = 8;
    public string TunerBand { get; set; } = "uhf";
    public bool AutoBoost { get; set; } = false;
    public int Ppm { get; set; }
    public bool PreferUsbDk { get; set; }
}

/// Port of the macOS TVEngine. All native calls run on one worker thread.
public sealed class Engine : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;
    void Set<T>(ref T field, T value, [CallerMemberName] string? name = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value)) return;
        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    }
    void Raise(string name) => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));

    // ---- worker ----
    readonly BlockingCollection<Action> work = new();
    readonly Thread worker;
    readonly Dispatcher ui;
    IntPtr ctx, player;
    uint tunedFreq, tunedBw;
    volatile bool cancel;
    int gen;
    int Bump() => Interlocked.Increment(ref gen);
    int unlockedPolls;
    Native.PlayerEventCb? eventCb;

    void Q(Action a) => work.Add(a);
    void UI(Action a) => ui.BeginInvoke(a);

    public Settings S { get; private set; } = new();
    public static string DataDir
    {
        get
        {
            var d = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "RTL TV");
            Directory.CreateDirectory(d);
            return d;
        }
    }

    // ---- observable state ----
    DeviceState deviceState = DeviceState.Connecting;
    public DeviceState DeviceState { get => deviceState; set => Set(ref deviceState, value); }
    public List<string> Devices { get; private set; } = new();
    public ObservableCollection<Channel> Channels { get; } = new();
    string? currentId;
    public string? CurrentId { get => currentId; set { Set(ref currentId, value); Raise(nameof(Current)); } }
    Channel? previewChannel;
    public Channel? PreviewChannel { get => previewChannel; set => Set(ref previewChannel, value); }
    public Channel? Current => Channels.FirstOrDefault(c => c.Id == CurrentId) ?? (PreviewChannel?.Id == CurrentId ? PreviewChannel : null);
    PlayState playState;
    public PlayState PlayState { get => playState; set { Set(ref playState, value); UpdateSleepPrevention(); } }
    SignalInfo signal = new();
    public SignalInfo Signal { get => signal; set => Set(ref signal, value); }
    public List<TrackInfo> Tracks { get; private set; } = new();
    int audioIndex = -1, subtitleIndex = -1;
    public int AudioIndex { get => audioIndex; set => Set(ref audioIndex, value); }
    public int SubtitleIndex { get => subtitleIndex; set => Set(ref subtitleIndex, value); }
    public string VideoInfo { get; private set; } = "";
    bool muted;
    public bool Muted { get => muted; set { Set(ref muted, value); ApplyVolume(); } }
    public double Volume { get => S.Volume; set { S.Volume = Math.Clamp(value, 0, 1); Raise(nameof(Volume)); ApplyVolume(); SaveSettings(); } }
    string? recordingPath;
    public string? RecordingPath { get => recordingPath; set { Set(ref recordingPath, value); UpdateSleepPrevention(); } }
    public DateTime RecordingStart { get; private set; }

    public Dictionary<string, List<EpgEvent>> Epg { get; private set; } = new();
    public event Action? EpgChanged;
    bool epgGrabbing;
    public bool EpgGrabbing { get => epgGrabbing; set => Set(ref epgGrabbing, value); }
    string epgProgress = "";
    public string EpgProgress { get => epgProgress; set => Set(ref epgProgress, value); }

    bool scanning;
    public bool Scanning { get => scanning; set => Set(ref scanning, value); }
    double scanProgress;
    public double ScanProgress { get => scanProgress; set => Set(ref scanProgress, value); }
    public ObservableCollection<string> ScanLog { get; } = new();

    // radio-style tuner
    public ObservableCollection<Channel> ManualServices { get; } = new();
    string manualMessage = "";
    public string ManualMessage { get => manualMessage; set => Set(ref manualMessage, value); }
    List<ScanStep> tunerPlan = new();
    public List<ScanStep> TunerPlan { get => tunerPlan; set { tunerPlan = value; Raise(nameof(TunerPlan)); Raise(nameof(TunerStep)); } }
    int tunerIndex;
    public int TunerIndex { get => tunerIndex; set { Set(ref tunerIndex, value); Raise(nameof(TunerStep)); } }
    public ScanStep? TunerStep => tunerIndex >= 0 && tunerIndex < tunerPlan.Count ? tunerPlan[tunerIndex] : null;
    bool tunerSeeking;
    public bool TunerSeeking { get => tunerSeeking; set => Set(ref tunerSeeking, value); }
    public bool TunerSpeak { get; set; }
    public bool SpeakSignal { get; set; }

    string deviceReport = "";
    public string DeviceReport { get => deviceReport; set => Set(ref deviceReport, value); }

    public IntPtr VideoHwnd { get; set; }
    IntPtr previewHwnd;
    public IntPtr PreviewHwnd
    {
        get => previewHwnd;
        set { previewHwnd = value; var h = value != IntPtr.Zero ? value : VideoHwnd; Q(() => { if (player != IntPtr.Zero) Native.player_set_window(player, h); }); }
    }

    /// Text to be announced by the screen reader (MainWindow raises UIA notifications).
    public event Action<string>? Announce;
    System.Speech.Synthesis.SpeechSynthesizer? synth;

    readonly DispatcherTimer signalTimer, epgTimer, speakTimer;

    public Engine()
    {
        ui = Dispatcher.CurrentDispatcher;
        worker = new Thread(() => { foreach (var a in work.GetConsumingEnumerable()) { try { a(); } catch (Exception e) { Log(e.ToString()); } } })
        { IsBackground = true, Name = "rtltv-backend" };
        worker.Start();
        signalTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        signalTimer.Tick += (_, _) => PollSignal();
        epgTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(4) };
        epgTimer.Tick += (_, _) => { PollEpg(); CheckScheduled(); };
        speakTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2.5) };
        speakTimer.Tick += (_, _) => { if (SpeakSignal) Say(Signal.Summary, true); };
    }

    static void Log(string s)
    {
        try { File.AppendAllText(Path.Combine(DataDir, "log.txt"), $"{DateTime.Now:s} {s}\n"); } catch { }
    }

    // ---- keep the display awake while watching ----
    [DllImport("kernel32.dll")] static extern uint SetThreadExecutionState(uint flags);
    const uint ES_CONTINUOUS = 0x80000000, ES_SYSTEM_REQUIRED = 0x1, ES_DISPLAY_REQUIRED = 0x2;
    bool keepAwake;

    void UpdateSleepPrevention()
    {
        bool watching = PlayState is PlayState.Playing or PlayState.Tuning || RecordingPath != null;
        if (watching == keepAwake) return;
        keepAwake = watching;
        // must be called on the UI thread (the state is per thread)
        SetThreadExecutionState(watching ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED : ES_CONTINUOUS);
    }

    // ---- lifecycle ----
    public void Start()
    {
        LoadSettings();
        LoadChannels();
        LoadProfiles();
        LoadEpg();
        LoadScheduled();
        OpenDevice();
        signalTimer.Start();
        epgTimer.Start();
        speakTimer.Start();
    }

    public void Shutdown()
    {
        SaveEpgNow();
        var done = new ManualResetEventSlim();
        Q(() =>
        {
            if (ctx != IntPtr.Zero) { Native.dvb_record_stop(ctx); Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero); }
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            if (ctx != IntPtr.Zero) { Native.dvb_close(ctx); ctx = IntPtr.Zero; }
            done.Set();
        });
        done.Wait(5000);
    }

    void LoadSettings()
    {
        try { S = JsonSerializer.Deserialize<Settings>(File.ReadAllText(Path.Combine(DataDir, "settings.json"))) ?? new(); } catch { S = new(); }
        if (string.IsNullOrEmpty(S.AudioLanguage)) S.AudioLanguage = L10n.IsLithuanian ? "lit" : "eng";
        L10n.Language = S.Language;
    }

    public void SaveSettings()
    {
        try { File.WriteAllText(Path.Combine(DataDir, "settings.json"), JsonSerializer.Serialize(S, new JsonSerializerOptions { WriteIndented = true })); } catch { }
    }

    public string RecordingsFolder => !string.IsNullOrEmpty(S.RecordingsPath) ? S.RecordingsPath
        : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "RTL TV");

    static bool UsbDkInstalled()
    {
        try
        {
            using var k = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\UsbDk");
            return k != null;
        }
        catch { return false; }
    }

    public void OpenDevice() => OpenDevice(null);

    public unsafe void OpenDevice(Action? after)
    {
        DeviceState = DeviceState.Connecting;
        int idx = S.DeviceIndex, gain = S.GainAuto ? -1 : (int)(S.GainDb * 10);
        int bias = S.BiasTee ? 1 : 0;
        bool preferDk = S.PreferUsbDk;
        Q(() =>
        {
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            if (ctx != IntPtr.Zero) { Native.dvb_close(ctx); ctx = IntPtr.Zero; }
            tunedFreq = 0;
            var err = new byte[64];
            bool dk = UsbDkInstalled();
            // WinUSB always first: a UsbDk attempt on a dongle that already has WinUSB makes Windows re-enumerate
            // it, so it vanishes for a few seconds and the WinUSB attempt right after finds nothing ("not found").
            // So: WinUSB, then (dongle may be re-enumerating, e.g. after a device report) WinUSB again after 3 s,
            // and UsbDk only as the last resort.
            _ = preferDk;
            var order = dk ? new[] { 0, 2, 1 } : new[] { 0, 2 };
            IntPtr c = IntPtr.Zero;
            string errStr = "", best = "";
            static int Rank(string e) => e == "busy" ? 3 : e == "unsupported-tuner" ? 2 : e.Length > 0 ? 1 : 0;
            int n = 0;
            var names = new List<string>();
            foreach (var step in order)
            {
                int mode = step == 1 ? 1 : 0;
                if (step == 2) Thread.Sleep(3000);
                Native.dvb_set_usbdk(mode);
                var arr = new Native.DevInfo[8];
                n = Native.dvb_list_devices(arr, 8);
                names.Clear();
                for (int i = 0; i < n; i++)
                {
                    var d = arr[i];
                    var prod = Native.Str(d.product, 128);
                    names.Add($"{(prod.Length > 0 ? prod : Native.Str(d.name, 128))} {Native.Str(d.serial, 64)}".Trim());
                }
                Array.Clear(err);
                c = Native.dvb_open(n > idx ? idx : 0, gain, bias, err, (nuint)err.Length);
                errStr = System.Text.Encoding.ASCII.GetString(err).TrimEnd('\0');
                Log($"open usbdk={mode} devices={n} result={(c != IntPtr.Zero ? "ok" : errStr)}");
                if (c != IntPtr.Zero) break;
                // keep the most telling error: a later backend that sees nothing must not hide "busy"
                if (Rank(errStr) > Rank(best)) best = errStr;
            }
            if (c == IntPtr.Zero) errStr = best;
            ctx = c;
            if (c != IntPtr.Zero && ppmSaved != 0) Native.dvb_set_ppm(c, ppmSaved);
            UI(() =>
            {
                Devices = names;
                Raise(nameof(Devices));
                if (c != IntPtr.Zero) { DeviceState = DeviceState.Ready; ResumePlayback(); }
                else if (errStr == "busy") DeviceState = dk ? DeviceState.Busy : DeviceState.DriverMissing;
                else if (errStr == "unsupported-tuner") DeviceState = DeviceState.Unsupported;
                else DeviceState = DeviceState.NoDevice;
                after?.Invoke();
            });
        });
    }

    /// Installs the USB driver. Preferred: WinUSB for the connected dongle with libwdi (wdi-simple, silent,
    /// administrator permission only) – the same driver Zadig installs. Fallback: the signed UsbDk driver.
    public static string DriverLogPath => Path.Combine(DataDir, "driver-install.log");
    /// raised with (title, text) when a text should be shown to the user in a window
    public event Action<string, string>? ShowText;

    static void DLog(string s)
    {
        try { File.AppendAllText(DriverLogPath, s.EndsWith('\n') ? s : s + "\n"); } catch { }
    }

    /// USB devices from pnputil, only the Realtek (VID_0BDA) ones, or all USB devices if none
    static string PnpRtl()
    {
        var all = PnpList();
        var blocks = all.Split("\n\n").Where(b => b.Contains("VID_0BDA", StringComparison.OrdinalIgnoreCase)).ToList();
        return blocks.Count > 0 ? string.Join("\n\n", blocks) : "(no VID_0BDA device in pnputil)\n" + all;
    }

    static string RtlSeen()
    {
        try
        {
            var vids = new ushort[8]; var pids = new ushort[8];
            Native.dvb_set_usbdk(0);
            int n = Native.dvb_find_rtl_usb(vids, pids, 8);
            var arr = new Native.DevInfo[8];
            int m = Native.dvb_list_devices(arr, 8);
            return $"libusb sees {n} RTL2832 USB device(s){(n > 0 ? ": " + string.Join(", ", Enumerable.Range(0, n).Select(k => $"{vids[k]:x4}:{pids[k]:x4}")) : "")}, librtlsdr lists {m}";
        }
        catch (Exception ex) { return "libusb check failed: " + ex.Message; }
    }

    public void InstallDriver() => InstallDriver(true);

    /// Installs the USB driver and writes everything to driver-install.log, which is shown and copied afterwards.
    /// Preferred: WinUSB for the connected dongle with libwdi (wdi-simple) – the same driver Zadig installs.
    /// Fallback: the signed UsbDk driver. During installation Windows re-enumerates the dongle (it disconnects
    /// for a few seconds) – we wait for it to come back before opening it.
    public void InstallDriver(bool show)
    {
        var wdi = Path.Combine(AppContext.BaseDirectory, "driver", "wdi-simple.exe");
        var msi = Path.Combine(AppContext.BaseDirectory, "driver", "UsbDk_1.0.22_x64.msi");
        var inf = Path.Combine(AppContext.BaseDirectory, "driver", "rtl-sdr.inf"); // in the ARM64 version
        Say(L10n.T("Installing driver…"));
        Q(() =>
        {
            // release the dongle so the driver can be replaced
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            if (ctx != IntPtr.Zero) { Native.dvb_close(ctx); ctx = IntPtr.Zero; }
            tunedFreq = 0;
        });
        Task.Run(() =>
        {
            bool ok = false;
            try { File.WriteAllText(DriverLogPath, ""); } catch { }
            DLog($"RTL TV driver installation log, {DateTime.Now:yyyy-MM-dd HH:mm:ss}");
            DLog($"{RuntimeInformation.OSDescription}, {RuntimeInformation.OSArchitecture}, app {AppContext.BaseDirectory}");
            DLog($"wdi-simple: {(File.Exists(wdi) ? "present" : "MISSING")}, UsbDk msi: {(File.Exists(msi) ? "present" : "MISSING")}, UsbDk installed: {UsbDkInstalled()}");
            DLog("\n=== BEFORE ===\n" + RtlSeen() + "\n" + PnpRtl());
            try
            {
                if (File.Exists(wdi))
                {
                    var vids = new ushort[8]; var pids = new ushort[8];
                    int n = 0;
                    try { Native.dvb_set_usbdk(0); n = Native.dvb_find_rtl_usb(vids, pids, 8); } catch (Exception ex) { DLog("find: " + ex.Message); }
                    if (n == 0) { vids[0] = 0x0bda; pids[0] = 0x2838; n = 1; DLog("no RTL2832 seen by libusb – trying 0bda:2838"); }
                    var dest = Path.Combine(Path.GetTempPath(), "rtltv-driver");
                    var bat = Path.Combine(DataDir, "driver-install.cmd");
                    var log = DriverLogPath;
                    for (int i = 0; i < n && !ok; i++)
                    {
                        // no --silent: we want wdi-simple's messages; --log 0 = most detail
                        string common = $"--name \"RTL-SDR (RTL2832U)\" --manufacturer \"RTL TV\" --vid 0x{vids[i]:X4} --pid 0x{pids[i]:X4} --type 0 --dest \"{dest}\" --stealth-cert --timeout 120000 --log 0";
                        // interface 0 = TV/SDR data (needed), interface 1 = infrared remote (MI_01, cosmetic);
                        // without --iid as a fallback for non-composite dongles. One batch = one administrator prompt.
                        var b = new System.Text.StringBuilder();
                        b.AppendLine("@echo off");
                        b.AppendLine("chcp 65001 >nul");
                        if (File.Exists(inf))
                        {
                            // one inf for every receiver and interface: sign it and put it in the driver store, then let
                            // Windows give it to what is connected (pnputil fails when nothing is, that is fine)
                            // (bare file names and a folder of Windows: wdi-simple cannot take paths with letters like "š")
                            var store = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Temp", "rtltv-driver");
                            b.AppendLine($"cd /d \"{Path.GetDirectoryName(wdi)}\"");
                            b.AppendLine($"wdi-simple.exe {common.Replace(dest, store)} --iid 0 --external rtl-sdr.inf >>\"{log}\" 2>&1");
                            b.AppendLine("set R=%errorlevel%");
                            b.AppendLine($">>\"{log}\" echo wdi-simple exit code %R%");
                            b.AppendLine("if not \"%R%\"==\"0\" exit /b %R%");
                            b.AppendLine($"pnputil /add-driver \"{Path.Combine(store, "rtl-sdr.inf")}\" /install >>\"{log}\" 2>&1");
                            b.AppendLine("exit /b 0");
                        }
                        b.AppendLine($">>\"{log}\" echo.");
                        b.AppendLine($">>\"{log}\" echo === wdi-simple interface 0, %date% %time% ===");
                        b.AppendLine($"\"{wdi}\" {common} --iid 0 >>\"{log}\" 2>&1");
                        b.AppendLine("set R=%errorlevel%");
                        b.AppendLine($">>\"{log}\" echo exit code %R%");
                        b.AppendLine("if not \"%R%\"==\"0\" goto plain");
                        b.AppendLine($">>\"{log}\" echo === wdi-simple interface 1 (infrared, optional) ===");
                        b.AppendLine($"\"{wdi}\" {common} --iid 1 >>\"{log}\" 2>&1");
                        b.AppendLine($">>\"{log}\" echo exit code %errorlevel%");
                        b.AppendLine("exit /b 0");
                        b.AppendLine(":plain");
                        b.AppendLine($">>\"{log}\" echo === wdi-simple without interface number ===");
                        b.AppendLine($"\"{wdi}\" {common} >>\"{log}\" 2>&1");
                        b.AppendLine("set R=%errorlevel%");
                        b.AppendLine($">>\"{log}\" echo exit code %R%");
                        b.AppendLine("exit /b %R%");
                        File.WriteAllText(bat, b.ToString());
                        DLog($"\n=== installing WinUSB for {vids[i]:x4}:{pids[i]:x4} (administrator prompt) ===");
                        try
                        {
                            var p = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("cmd.exe", $"/c \"\"{bat}\"\"")
                                { UseShellExecute = true, Verb = "runas", WindowStyle = System.Diagnostics.ProcessWindowStyle.Hidden });
                            p?.WaitForExit();
                            DLog($"result: exit code {p?.ExitCode}");
                            if (p?.ExitCode == 0) ok = true;
                        }
                        catch (System.ComponentModel.Win32Exception ex) { DLog("administrator prompt refused or failed: " + ex.Message); }
                    }
                    if (ok) { S.PreferUsbDk = false; SaveSettings(); }
                }
                if (!ok && RuntimeInformation.OSArchitecture == Architecture.X64 && File.Exists(msi))
                {
                    DLog("\n=== WinUSB failed – installing UsbDk ===");
                    var ulog = Path.Combine(DataDir, "usbdk-msi.log");
                    try
                    {
                        var p = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("msiexec.exe", $"/i \"{msi}\" /passive /norestart /l*v \"{ulog}\"")
                        { UseShellExecute = true, Verb = "runas" });
                        p?.WaitForExit();
                        ok = p?.ExitCode is 0 or 3010;
                        DLog($"msiexec exit code {p?.ExitCode}");
                        try { foreach (var l in File.ReadAllLines(ulog).Where(l => l.Contains("Return value 3") || l.Contains("error", StringComparison.OrdinalIgnoreCase)).Take(30)) DLog("  " + l); } catch { }
                    }
                    catch (System.ComponentModel.Win32Exception ex) { DLog("administrator prompt refused or failed: " + ex.Message); }
                    if (ok) { S.PreferUsbDk = true; SaveSettings(); }
                }
            }
            catch (Exception e) { DLog("driver install exception: " + e); }

            // the dongle drops off the bus while the driver is swapped – wait up to 30 s for it to come back
            if (ok)
            {
                UI(() => Say(L10n.T("Waiting for the receiver to reconnect…")));
                DLog("\n=== waiting for the receiver to reconnect ===");
                for (int k = 0; k < 30; k++)
                {
                    Thread.Sleep(1000);
                    var seen = RtlSeen();
                    if (k % 5 == 4 || !seen.StartsWith("libusb sees 0")) DLog($"{k + 1} s: {seen}");
                    if (!seen.StartsWith("libusb sees 0") && k >= 2) break;
                }
            }
            DLog("\n=== AFTER ===\n" + RtlSeen() + "\n" + PnpRtl());
            UI(() =>
            {
                Say(ok ? L10n.T("Driver installed. Reconnect the receiver if it is not found.") : L10n.T("Driver installation failed or was cancelled."));
                OpenDevice(() =>
                {
                    DLog($"\n=== opening the receiver: {DeviceState} ===");
                    try
                    {
                        var lines = File.ReadAllLines(Path.Combine(DataDir, "log.txt"));
                        foreach (var l in lines.Skip(Math.Max(0, lines.Length - 6))) DLog("  " + l);
                    }
                    catch { }
                    string text = "";
                    try { text = File.ReadAllText(DriverLogPath); } catch { }
                    try { Clipboard.SetText(text); } catch { }
                    if (show) ShowText?.Invoke(L10n.T("Driver installation log"), text);
                    Say(L10n.T("Driver installation log copied to the clipboard."));
                });
            });
        });
    }

    /// log written by the setup program (installer) when it installed the driver
    static string SetupDriverLog()
    {
        try { return "\n--- driver installed by the setup program ---\n" + File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "driver", "setup-driver.log")); }
        catch { return ""; }
    }

    public void ShowDriverLog()
    {
        string text;
        try { text = File.ReadAllText(DriverLogPath); } catch { text = L10n.T("The driver has not been installed from this app yet."); }
        text += SetupDriverLog();
        ShowText?.Invoke(L10n.T("Driver installation log"), text);
    }

    public void ApplyGain()
    {
        int gain = S.GainAuto ? -1 : (int)(S.GainDb * 10);
        SaveSettings();
        Q(() => { if (ctx != IntPtr.Zero) Native.dvb_set_gain(ctx, gain); });
    }

    public void ApplyBias()
    {
        int on = S.BiasTee ? 1 : 0;
        SaveSettings();
        Q(() => { if (ctx != IntPtr.Zero) Native.dvb_set_bias_tee(ctx, on); });
    }

    void ResumePlayback()
    {
        if (Channels.Count == 0) return;
        var target = Channels[0];
        if (S.StartLast && Channels.FirstOrDefault(c => c.Id == S.LastChannel) is { } last) target = last;
        Play(target);
    }

    // ---- channels ----
    void LoadChannels()
    {
        try
        {
            var list = JsonSerializer.Deserialize<List<Channel>>(File.ReadAllText(Path.Combine(DataDir, "channels.json")));
            if (list != null) foreach (var c in list) Channels.Add(c);
        }
        catch { }
    }

    public void SaveChannels()
    {
        try { File.WriteAllText(Path.Combine(DataDir, "channels.json"), JsonSerializer.Serialize(Channels.ToList())); } catch { }
    }

    public int Number(Channel ch) => Channels.IndexOf(Channels.FirstOrDefault(c => c.Id == ch.Id) ?? ch) + 1;

    public void ToggleFavorite(Channel ch) { ch.Favorite = !ch.Favorite; SaveChannels(); Raise(nameof(Channels)); }
    public void Rename(Channel ch, string name) { if (name.Length > 0) { ch.Name = name; SaveChannels(); Raise(nameof(Channels)); } }
    public void Delete(Channel ch) { Channels.Remove(ch); SaveChannels(); if (CurrentId == ch.Id) StopPlayback(); }
    public void Move(Channel ch, int d)
    {
        int i = Channels.IndexOf(ch), j = i + d;
        if (i < 0 || j < 0 || j >= Channels.Count) return;
        Channels.Move(i, j);
        SaveChannels();
    }

    // ---- playback ----
    DispatcherTimer? zapTimer;

    // ---- signal boost ----
    readonly Dictionary<uint, Native.Tuning> profiles = new();   // backend thread
    public HashSet<uint> BoostedFreqs { get; private set; } = new();
    readonly HashSet<uint> autoBoostTried = new();
    readonly IntPtr boostCancel = System.Runtime.InteropServices.Marshal.AllocHGlobal(4);
    Native.BoostCb? boostCbKeep;
    bool boosting;
    public bool Boosting { get => boosting; set => Set(ref boosting, value); }
    DateTime? weakSince;
    static string ProfilesPath => Path.Combine(DataDir, "boost.json");

    /// tune with the saved boost profile of this frequency, or normal settings
    int TuneP(uint freq, uint bw, int timeout)
    {
        if (profiles.TryGetValue(freq, out var t)) { t.valid = 1; Native.dvb_set_tuning(ctx, ref t); }
        else Native.dvb_clear_tuning(ctx, IntPtr.Zero);
        return Native.dvb_tune(ctx, freq, bw, timeout);
    }

    void LoadProfiles()
    {
        try
        {
            var d = JsonSerializer.Deserialize<Dictionary<string, double[]>>(File.ReadAllText(ProfilesPath)) ?? new();
            foreach (var (k, v) in d)
            {
                if (!uint.TryParse(k, out var f) || v.Length < 18) continue;
                bool n18 = v.Length >= 22;   // old profiles have 14 knobs
                int m = n18 ? 18 : 14;
                var t = new Native.Tuning
                {
                    valid = 1, lna = (int)v[0], mix = (int)v[1], vga = (int)v[2], lo = (int)v[3], lpf = (int)v[4], filtcal = (int)v[5],
                    hpf = (int)v[6], filtgain = (int)v[7], imrph = (int)v[8], imrgn = (int)v[9], dagc = (int)v[10], trkp = (int)v[11],
                    trki = (int)v[12], crthd = (int)v[13],
                    inc = n18 ? (int)v[14] : 1, cci = n18 ? (int)v[15] : 1, aci = n18 ? (int)v[16] : 1, lg3 = n18 ? (int)v[17] : 0x18,
                    cnr_before = v[m], per_before = v[m + 1], cnr_after = v[m + 2], per_after = v[m + 3]
                };
                profiles[f] = t;
            }
        }
        catch { }
        BoostedFreqs = profiles.Keys.ToHashSet();
    }

    void SaveProfiles(Dictionary<uint, Native.Tuning> p)
    {
        var d = p.ToDictionary(kv => kv.Key.ToString(CultureInfo.InvariantCulture), kv =>
        {
            var t = kv.Value;
            return new double[] { t.lna, t.mix, t.vga, t.lo, t.lpf, t.filtcal, t.hpf, t.filtgain, t.imrph, t.imrgn, t.dagc, t.trkp, t.trki, t.crthd,
                t.inc, t.cci, t.aci, t.lg3, t.cnr_before, t.per_before, t.cnr_after, t.per_after };
        });
        try { File.WriteAllText(ProfilesPath, JsonSerializer.Serialize(d)); } catch { }
    }

    /// Optimise the receiver for the current multiplex (1–4 minutes); playback pauses meanwhile.
    public void BoostSignal() => BoostSignal(false);
    public void BoostSignal(bool automatic)
    {
        if (DeviceState != DeviceState.Ready || Boosting || Scanning || Current is not { } cur) return;
        if (Boosting) return;
        uint freq = cur.Freq, bw = cur.Bw;
        autoBoostTried.Add(freq);
        Boosting = true;
        Say(automatic ? L10n.T("The signal is weak. Boosting the signal, this takes a few minutes…") : L10n.T("Boosting the signal, this takes a few minutes…"));
        System.Runtime.InteropServices.Marshal.WriteInt32(boostCancel, 0);
        int lastQuarter = 0;
        boostCbKeep = (_, pct) => { if (pct / 25 > lastQuarter && pct < 100) { lastQuarter = pct / 25; UI(() => Say(L10n.F("Boosting: {0} percent", pct))); } };
        var was = cur;
        Q(() =>
        {
            if (ctx == IntPtr.Zero) return;
            Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            tunedFreq = 0;
            int r = Native.dvb_boost(ctx, freq, bw, out var t, boostCancel, boostCbKeep!, IntPtr.Zero);
            if (r == 1) profiles[freq] = t;
            var snapshot = new Dictionary<uint, Native.Tuning>(profiles);
            bool cancelled = System.Runtime.InteropServices.Marshal.ReadInt32(boostCancel) != 0;
            Log($"boost {freq} -> {r}: {t.cnr_before:0.0} dB {t.per_before:P0} -> {t.cnr_after:0.0} dB {t.per_after:P0}");
            UI(() =>
            {
                Boosting = false;
                BoostedFreqs = snapshot.Keys.ToHashSet();
                if (r == 1)
                {
                    SaveProfiles(snapshot);
                    Say(L10n.F("Signal boosted: before {0} dB and {0} percent errors, now {0} dB and {0} percent errors.",
                        t.cnr_before.ToString("0", CultureInfo.InvariantCulture), (int)Math.Round(t.per_before * 100),
                        t.cnr_after.ToString("0", CultureInfo.InvariantCulture), (int)Math.Round(t.per_after * 100)));
                }
                else if (r == 0) Say(L10n.T("No better receiver settings were found. The signal is limited by the antenna."));
                else if (!cancelled) Say(L10n.T("Signal boost is not possible: no signal on this frequency."));
                if (CurrentId == was.Id) Play(was);
            });
        });
    }

    public void CancelBoost() => System.Runtime.InteropServices.Marshal.WriteInt32(boostCancel, 1);

    public void ResetBoost()
    {
        if (Current is not { } cur) return;
        Q(() =>
        {
            profiles.Remove(cur.Freq);
            var snapshot = new Dictionary<uint, Native.Tuning>(profiles);
            tunedFreq = 0;
            UI(() =>
            {
                BoostedFreqs = snapshot.Keys.ToHashSet();
                SaveProfiles(snapshot);
                autoBoostTried.Remove(cur.Freq);
                Say(L10n.T("Signal boost removed for this multiplex."));
                Play(cur);
            });
        });
    }

    void CheckAutoBoost(SignalInfo s)
    {
        if (!S.AutoBoost || Boosting || Scanning || DeviceState != DeviceState.Ready || Current is not { } cur || cur.IsWeakMux
            || BoostedFreqs.Contains(cur.Freq) || autoBoostTried.Contains(cur.Freq) || s.Freq != cur.Freq
            || PlayState is not (PlayState.Playing or PlayState.Tuning or PlayState.NoSignal)) { weakSince = null; return; }
        bool weak = s.HasSignal && (!s.Locked || s.ErrorPercent > 3);
        if (!weak) { weakSince = null; return; }
        weakSince ??= DateTime.Now;
        if ((DateTime.Now - weakSince.Value).TotalSeconds > 10) { weakSince = null; BoostSignal(true); }
    }

    public void Play(Channel ch, bool preview = false)
    {
        if (DeviceState != DeviceState.Ready) return;
        if (Boosting && CurrentId != ch.Id) CancelBoost();
        if (!preview) PreviewChannel = null;
        CurrentId = ch.Id;
        if (!preview) { S.LastChannel = ch.Id; SaveSettings(); }
        PlayState = PlayState.Tuning;
        Tracks = new(); Raise(nameof(Tracks));
        AudioIndex = -1; SubtitleIndex = -1;
        StopRecording();
        if (S.Announce)
        {
            var text = $"{Number(ch)}. {ch.Name}";
            if (NowNext(ch).now is { } now) text += $". {L10n.T("Now")}: {now.Title}";
            Say(text);
        }
        zapTimer?.Stop();
        zapTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(150) };
        zapTimer.Tick += (_, _) => { zapTimer.Stop(); var c = ch; Q(() => StartChannel(c)); };
        zapTimer.Start();
    }

    void StartChannel(Channel ch)
    {
        if (ctx == IntPtr.Zero) return;
        Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
        if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
        string? cur = null;
        ui.Invoke(() => cur = CurrentId);
        if (cur != ch.Id) return;

        if (ch.IsWeakMux)
        {
            TuneP(ch.Freq, ch.Bw, 4000);
            tunedFreq = ch.Freq; tunedBw = ch.Bw;
            List<Channel> svcs = new();
            for (int k = 0; k < 6; k++)   // about 30 s
            {
                string? c2 = null;
                ui.Invoke(() => c2 = CurrentId);
                if (c2 != ch.Id) return;
                Native.dvb_wait_services(ctx, 5000);
                svcs = Services(ch.Freq, ch.Bw);
                if (svcs.Count > 0) break;
            }
            Native.dvb_get_signal(ctx, out var sg);
            var list = svcs; double cnr = sg.cnr; bool has = sg.has_signal != 0;
            UI(() =>
            {
                if (CurrentId != ch.Id) return;
                int i = Channels.ToList().FindIndex(x => x.Id == ch.Id);
                if (list.Count == 0)
                {
                    PlayState = PlayState.NoSignal;
                    Say(has ? L10n.F("Multiplex found, but the signal is too weak: {0} dB. About 20 dB is needed.", cnr.ToString("0", CultureInfo.InvariantCulture)) : L10n.T("No signal"));
                    if (i >= 0) { Channels[i] = Channel.WeakMux(ch.Freq, ch.Bw, cnr); SaveChannels(); }
                    // try to boost a weak multiplex once, then read its channels again
                    if (has && S.AutoBoost && !BoostedFreqs.Contains(ch.Freq) && !autoBoostTried.Contains(ch.Freq)) BoostSignal(true);
                    else
                    {
                        Say(L10n.T("Watching this multiplex. It will start playing by itself when the signal improves."));
                        var t = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
                        t.Tick += (_, _) => { t.Stop(); DxWatch(ch, cnr, 0); };
                        t.Start();
                    }
                }
                else if (i >= 0)
                {
                    Channels.RemoveAt(i);
                    foreach (var n in list.Where(n => !Channels.Any(x => x.Id == n.Id)).Reverse()) Channels.Insert(i, n);
                    SaveChannels();
                    Say(L10n.F("{0} services found.", list.Count));
                    if (list.FirstOrDefault(x => !x.Scrambled) is { } first) Play(first);
                }
            });
            return;
        }
        if (ch.Scrambled)
        {
            UI(() => { if (CurrentId == ch.Id) PlayState = PlayState.Scrambled; });
            if (tunedFreq != ch.Freq) { TuneP(ch.Freq, ch.Bw, 3000); tunedFreq = ch.Freq; tunedBw = ch.Bw; }
            return;
        }
        bool locked = true;
        if (tunedFreq != ch.Freq || tunedBw != ch.Bw)
        {
            locked = TuneP(ch.Freq, ch.Bw, 3000) == 1;
            tunedFreq = ch.Freq;
            tunedBw = ch.Bw;
        }
        eventCb ??= (ev, _) => PlayerEvent(ev);
        var p = Native.player_create(IntPtr.Zero, eventCb, IntPtr.Zero);
        if (p == IntPtr.Zero) return;
        Native.player_set_window(p, PreviewHwnd != IntPtr.Zero ? PreviewHwnd : VideoHwnd);
        Native.player_set_audio_language(p, Native.Utf8Z(S.AudioLanguage));
        Native.player_set_deinterlace(p, S.Deinterlace ? 1 : 0);
        Native.player_set_volume(p, (float)(Muted ? 0 : S.Volume));
        Native.player_set_subtitles(p, S.SubtitlesDefault ? 1 : 0);
        player = p;
        Native.dvb_select_service(ctx, ch.Sid, Native.PlayerFeed, p);
        UI(() => { if (CurrentId == ch.Id) PlayState = locked ? PlayState.Tuning : PlayState.NoSignal; });
    }

    unsafe void PlayerEvent(int ev)
    {
        switch (ev)
        {
            case Native.EV_STREAMS:
                Q(() =>
                {
                    if (player == IntPtr.Zero) return;
                    var arr = new Native.Track[32];
                    int n = Native.player_get_tracks(player, arr, 32);
                    int a = Native.player_current_audio(player), s = Native.player_current_subtitle(player);
                    var list = new List<TrackInfo>();
                    for (int i = 0; i < n; i++)
                    {
                        var t = arr[i];
                        list.Add(new TrackInfo
                        {
                            Index = t.index, Kind = t.kind, Codec = Native.Str(t.codec, 32), Lang = Native.Str(t.lang, 8),
                            Channels = t.channels, AudioDescription = t.audio_description != 0
                        });
                    }
                    UI(() => { Tracks = list; Raise(nameof(Tracks)); AudioIndex = a; SubtitleIndex = s; });
                });
                break;
            case Native.EV_FIRST_VIDEO:
            case Native.EV_FIRST_AUDIO:
            case Native.EV_DATA_BACK:
                Q(() =>
                {
                    int w = 0, h = 0, il = 0;
                    if (player != IntPtr.Zero) Native.player_video_info(player, out w, out h, IntPtr.Zero, out il);
                    UI(() =>
                    {
                        if (PlayState != PlayState.Scrambled) PlayState = PlayState.Playing;
                        VideoInfo = w > 0 ? $"{w}×{h}{(il != 0 ? " (" + L10n.T("interlaced") + ")" : "")}" : "";
                        Raise(nameof(VideoInfo));
                    });
                });
                break;
            case Native.EV_NO_DATA:
                UI(() => { if (PlayState is PlayState.Playing or PlayState.Tuning) PlayState = PlayState.NoSignal; });
                break;
        }
    }

    public void StopPlayback()
    {
        CurrentId = null;
        PlayState = PlayState.Idle;
        StopRecording();
        Q(() =>
        {
            if (ctx != IntPtr.Zero) Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
        });
    }

    public void Next() => StepChannel(1);
    public void Previous() => StepChannel(-1);
    void StepChannel(int d)
    {
        if (Channels.Count == 0) return;
        int i = Channels.ToList().FindIndex(c => c.Id == CurrentId);
        int j = i + d;
        if (j >= Channels.Count) j = 0;
        if (j < 0) j = Channels.Count - 1;
        Play(Channels[j]);
    }
    public void PlayNumber(int n) { if (n >= 1 && n <= Channels.Count) Play(Channels[n - 1]); }

    void ApplyVolume()
    {
        float v = (float)(Muted ? 0 : S.Volume);
        Q(() => { if (player != IntPtr.Zero) Native.player_set_volume(player, v); });
    }
    public void VolumeStep(double d) { Muted = false; Volume = S.Volume + d; }

    public void SelectAudio(int idx) { AudioIndex = idx; Q(() => { if (player != IntPtr.Zero) Native.player_select_audio(player, idx); }); }
    public void SelectSubtitle(int idx) { SubtitleIndex = idx; Q(() => { if (player != IntPtr.Zero) Native.player_select_subtitle(player, idx); }); }
    public void SetDeinterlace(bool on) { S.Deinterlace = on; SaveSettings(); Q(() => { if (player != IntPtr.Zero) Native.player_set_deinterlace(player, on ? 1 : 0); }); }

    // ---- signal ----
    bool pollPending;
    unsafe void PollSignal()
    {
        if (pollPending) return;
        pollPending = true;
        Q(() =>
        {
            try
            {
                if (ctx == IntPtr.Zero) return;
                if (Native.dvb_is_alive(ctx) == 0) { UI(() => { DeviceState = DeviceState.Lost; PlayState = PlayState.Idle; }); return; }
                Native.dvb_get_signal(ctx, out var s);
                var info = new SignalInfo
                {
                    Locked = s.locked != 0, HasSignal = s.has_signal != 0, Strength = s.strength, Cnr = s.cnr, Per = s.per,
                    Modulation = Native.Str(s.modulation, 8), CodeRate = Native.Str(s.code_rate, 8), Guard = Native.Str(s.guard, 8),
                    Fft = Native.Str(s.fft, 4), Freq = s.freq, Bw = s.bw
                };
                if (s.locked == 0 && player != IntPtr.Zero)
                {
                    unlockedPolls++;
                    if (unlockedPolls % 10 == 9) Native.dvb_restart_acquisition(ctx);
                }
                else unlockedPolls = 0;
                UI(() => { Signal = info; CheckAutoBoost(info); });
            }
            finally { UI(() => pollPending = false); }
        });
    }

    public void Say(string text, bool forceSpeech = false)
    {
        Announce?.Invoke(text);
        if (forceSpeech || TunerSpeak && forceSpeech)
        {
            try
            {
                synth ??= new System.Speech.Synthesis.SpeechSynthesizer();
                synth.SpeakAsyncCancelAll();
                synth.SpeakAsync(text);
            }
            catch { }
        }
    }

    // ---- recording ----
    public void ToggleRecording()
    {
        if (RecordingPath != null) { StopRecording(); return; }
        if (Current is not { } ch || PlayState is not (PlayState.Playing or PlayState.Tuning)) return;
        var title = ch.Name;
        if (NowNext(ch).now is { } now) title += " - " + now.Title;
        BeginRecording(title);
    }

    void BeginRecording(string title)
    {
        var folder = RecordingsFolder;
        Directory.CreateDirectory(folder);
        foreach (var c in Path.GetInvalidFileNameChars()) title = title.Replace(c, '-');
        var path = Path.Combine(folder, $"{title} {DateTime.Now:yyyy-MM-dd HH.mm}.ts");
        Q(() =>
        {
            if (ctx == IntPtr.Zero) return;
            bool ok = Native.dvb_record_start(ctx, Native.Utf8Z(path)) == 0;
            UI(() => { if (ok) { RecordingStart = DateTime.Now; RecordingPath = path; } });
        });
    }

    public void StopRecording()
    {
        if (RecordingPath == null) return;
        RecordingPath = null;
        activeScheduledId = null;
        Q(() => { if (ctx != IntPtr.Zero) Native.dvb_record_stop(ctx); });
    }

    // ---- scheduled recordings (TV guide timer) ----
    public List<ScheduledRecording> Scheduled { get; private set; } = new();
    public event Action? ScheduledChanged;
    string? activeScheduledId;
    static string ScheduledPath => Path.Combine(DataDir, "scheduled.json");

    public bool IsScheduled(EpgEvent ev, Channel ch) =>
        Scheduled.Any(s => s.ChannelId == ch.Id && s.EventId == ev.EventId && s.Start == ev.Start);

    public void ScheduleRecording(EpgEvent ev, Channel ch)
    {
        var rec = new ScheduledRecording { ChannelId = ch.Id, EpgKey = ch.EpgKey, EventId = ev.EventId,
            Title = $"{ch.Name} - {ev.Title}", Start = ev.Start, End = ev.End };
        if (Scheduled.Any(s => s.Id == rec.Id)) return;
        Scheduled.Add(rec);
        Scheduled.Sort((a, b) => a.Start.CompareTo(b.Start));
        SaveScheduled();
        Say(L10n.F("Scheduled: {0}", ev.Title));
    }

    public void CancelScheduled(EpgEvent ev, Channel ch)
    {
        Scheduled.RemoveAll(s => s.ChannelId == ch.Id && s.EventId == ev.EventId && s.Start == ev.Start);
        SaveScheduled();
        Say(L10n.T("Recording cancelled."));
    }

    public void CancelScheduled(string id)
    {
        if (id == activeScheduledId) StopRecording();
        Scheduled.RemoveAll(s => s.Id == id);
        SaveScheduled();
    }

    void LoadScheduled()
    {
        try
        {
            if (File.Exists(ScheduledPath))
                Scheduled = (JsonSerializer.Deserialize<List<ScheduledRecording>>(File.ReadAllText(ScheduledPath)) ?? new())
                    .Where(s => !s.IsPast).ToList();
        }
        catch { Scheduled = new(); }
    }

    void SaveScheduled()
    {
        try { File.WriteAllText(ScheduledPath, JsonSerializer.Serialize(Scheduled)); } catch { }
        ScheduledChanged?.Invoke();
    }

    /// Called every few seconds: start / stop scheduled recordings on time.
    void CheckScheduled()
    {
        var now = DateTime.UtcNow;
        if (Scheduled.RemoveAll(s => s.IsPast && s.Id != activeScheduledId) > 0) SaveScheduled();
        if (activeScheduledId is { } aid)
        {
            var rec = Scheduled.FirstOrDefault(s => s.Id == aid);
            if (rec == null || !rec.IsDue(now))
            {
                StopRecording();
                Say(L10n.T("Scheduled recording finished."));
                Scheduled.RemoveAll(s => s.Id == aid);
                SaveScheduled();
            }
            return;
        }
        if (RecordingPath != null || DeviceState != DeviceState.Ready || Scanning || Boosting || Calibrating) return;
        var due = Scheduled.FirstOrDefault(s => s.IsDue(now));
        if (due == null) return;
        var ch = Channels.FirstOrDefault(c => c.Id == due.ChannelId);
        if (ch == null) return;
        activeScheduledId = due.Id;
        if (CurrentId != ch.Id) Play(ch);
        var t = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
        t.Tick += (_, _) =>
        {
            t.Stop();
            if (activeScheduledId == due.Id && RecordingPath == null) BeginRecording(due.Title);
        };
        t.Start();
    }

    // ---- frequency (crystal) correction ----
    int ppmSaved => S.Ppm;
    public int Ppm => S.Ppm;
    bool calibrating;
    public bool Calibrating { get => calibrating; set => Set(ref calibrating, value); }
    int calibrateProgress;
    public int CalibrateProgress { get => calibrateProgress; set => Set(ref calibrateProgress, value); }
    Native.BoostCb? calibrateCbKeep;

    public void SetPpm(int value)
    {
        int v = Math.Clamp(value, -200, 200);
        S.Ppm = v;
        SaveSettings();
        Raise(nameof(Ppm));
        Q(() => { if (ctx != IntPtr.Zero) Native.dvb_set_ppm(ctx, v); });
    }

    /// Measure the dongle's crystal error on the current (strong) multiplex and apply it (~30 s).
    public void CalibratePpm()
    {
        if (DeviceState != DeviceState.Ready || Calibrating || Boosting || Scanning || Current is not { } cur) return;
        uint freq = cur.Freq, bw = cur.Bw;
        Calibrating = true;
        CalibrateProgress = 0;
        Say(L10n.T("Measuring the frequency error, this takes about half a minute…"));
        System.Runtime.InteropServices.Marshal.WriteInt32(boostCancel, 0);
        calibrateCbKeep = (_, pct) => UI(() => CalibrateProgress = pct);
        var was = cur;
        Q(() =>
        {
            if (ctx == IntPtr.Zero) { UI(() => Calibrating = false); return; }
            Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            tunedFreq = 0;
            int r = Native.dvb_calibrate_ppm(ctx, freq, bw, out int got, boostCancel, calibrateCbKeep!, IntPtr.Zero);
            bool cancelled = System.Runtime.InteropServices.Marshal.ReadInt32(boostCancel) != 0;
            Log($"calibrate {freq} -> {r}: {got} ppm");
            UI(() =>
            {
                Calibrating = false;
                if (r == 1)
                {
                    S.Ppm = got;
                    SaveSettings();
                    Raise(nameof(Ppm));
                    Say(L10n.F("Frequency calibrated: {0} ppm.", got));
                }
                else if (!cancelled) Say(L10n.T("Could not calibrate: no clear signal on this channel."));
                if (CurrentId == was.Id) Play(was);
            });
        });
    }

    public void CancelCalibrate() => System.Runtime.InteropServices.Marshal.WriteInt32(boostCancel, 1);

    // ---- EPG ----
    public (EpgEvent? now, EpgEvent? next) NowNext(Channel ch)
    {
        if (!Epg.TryGetValue(ch.EpgKey, out var list)) return (null, null);
        var d = DateTime.UtcNow;
        int i = list.FindIndex(e => e.IsOn(d));
        if (i >= 0) return (list[i], i + 1 < list.Count ? list[i + 1] : null);
        return (null, list.FirstOrDefault(e => e.Start > d));
    }

    public List<EpgEvent> EventsFor(Channel ch, DateTime localDay)
    {
        var start = localDay.Date.ToUniversalTime();
        var end = start.AddDays(1);
        return Epg.TryGetValue(ch.EpgKey, out var l) ? l.Where(e => e.End > start && e.Start < end).ToList() : new();
    }

    uint epgVersion = uint.MaxValue;
    void PollEpg()
    {
        Q(() =>
        {
            if (ctx == IntPtr.Zero) return;
            uint v = Native.dvb_epg_version(ctx);
            if (v == epgVersion) return;
            epgVersion = v;
            int n = Native.dvb_epg_snapshot(ctx, out var ptr);
            var fresh = new Dictionary<string, List<EpgEvent>>();
            int size = Marshal.SizeOf<Native.Event>();
            for (int i = 0; i < n; i++)
            {
                var e = Marshal.PtrToStructure<Native.Event>(ptr + i * size);
                var key = $"{e.onid}-{e.tsid}-{e.sid}";
                if (!fresh.TryGetValue(key, out var l)) fresh[key] = l = new();
                l.Add(new EpgEvent
                {
                    Key = key, EventId = e.event_id, Start = DateTimeOffset.FromUnixTimeSeconds(e.start).UtcDateTime, Duration = e.duration,
                    Title = Native.FromUtf8(e.title), Text = Native.FromUtf8(e.text), Content = e.content, Rating = e.rating
                });
            }
            if (ptr != IntPtr.Zero) Native.dvb_epg_free(ptr, n);
            UI(() => MergeEpg(fresh));
        });
    }

    void MergeEpg(Dictionary<string, List<EpgEvent>> fresh)
    {
        var cutoff = DateTime.UtcNow.AddHours(-6);
        foreach (var (key, list) in fresh)
        {
            var sorted = list.OrderBy(e => e.Start).ToList();
            var old = Epg.TryGetValue(key, out var o) ? o.Where(e => e.End > cutoff) : Enumerable.Empty<EpgEvent>();
            var first = sorted.First().Start; var last = sorted.Last().End;
            var byStart = old.Where(e => e.End <= first || e.Start >= last).ToDictionary(e => e.Start);
            foreach (var e in sorted) byStart[e.Start] = e;
            Epg[key] = byStart.Values.OrderBy(e => e.Start).ToList();
        }
        EpgChanged?.Invoke();
        Raise(nameof(Epg));
        ScheduleEpgSave();
    }

    void LoadEpg()
    {
        try
        {
            var d = JsonSerializer.Deserialize<Dictionary<string, List<EpgEvent>>>(File.ReadAllText(Path.Combine(DataDir, "epg.json")));
            if (d != null)
            {
                var cutoff = DateTime.UtcNow.AddHours(-6);
                Epg = d.ToDictionary(kv => kv.Key, kv => kv.Value.Where(e => e.End > cutoff).ToList());
            }
        }
        catch { }
    }

    DispatcherTimer? epgSaveTimer;
    void ScheduleEpgSave()
    {
        epgSaveTimer?.Stop();
        epgSaveTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(10) };
        epgSaveTimer.Tick += (_, _) => { epgSaveTimer.Stop(); SaveEpgNow(); };
        epgSaveTimer.Start();
    }

    void SaveEpgNow()
    {
        var snap = Epg.ToDictionary(kv => kv.Key, kv => kv.Value.ToList());
        try { File.WriteAllText(Path.Combine(DataDir, "epg.json"), JsonSerializer.Serialize(snap)); } catch { }
    }

    public void GrabEpg()
    {
        if (DeviceState != DeviceState.Ready || EpgGrabbing || Scanning) return;
        var muxes = Channels.GroupBy(c => c.Freq).Select(g => (g.Key, g.First().Bw)).ToList();
        if (muxes.Count == 0) return;
        var resume = Current;
        EpgGrabbing = true;
        StopRecording();
        cancel = false;
        Q(() =>
        {
            Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            uint lastVer = 0;
            for (int i = 0; i < muxes.Count && !cancel; i++)
            {
                int k = i;
                UI(() => EpgProgress = L10n.F("Updating guide… {0} of {0}", k + 1, muxes.Count));
                if (TuneP(muxes[i].Key, muxes[i].Bw, 3000) != 1) continue;
                uint last = Native.dvb_epg_sections(ctx);
                double stable = 0, total = 0;
                while (total < 40 && stable < 5 && !cancel)
                {
                    Thread.Sleep(500);
                    total += 0.5;
                    uint now = Native.dvb_epg_sections(ctx);
                    stable = now == last ? stable + 0.5 : 0;
                    last = now;
                    uint v = Native.dvb_epg_version(ctx);
                    if (v == lastVer) stable += 0.5; else { stable = 0; lastVer = v; }
                }
            }
            tunedFreq = 0;
            UI(() =>
            {
                EpgGrabbing = false;
                EpgProgress = "";
                PollEpg();
                if (resume != null) Play(resume);
            });
        });
    }

    public void CancelLongTask() => cancel = true;

    // ---- scanning ----
    /// Channels of weak / missing multiplexes announced by the strong ones (NIT frequency + SDT other); backend thread.
    unsafe List<Channel> NetworkChannels(List<Channel> found, List<string> lines)
    {
        var outl = new List<Channel>();
        var arr = new Native.NetSvc[512];
        int n = Native.dvb_get_network(ctx, arr, 512);
        foreach (var g in arr.Take(n).Where(x => x.freq > 0).GroupBy(x => x.freq).OrderBy(x => x.Key))
        {
            uint nf = g.Key;
            bool Near(uint f) => Math.Abs((long)f - nf) <= 250_000;
            if (found.Any(x => !x.IsWeakMux && Near(x.Freq))) continue;
            uint freq = found.FirstOrDefault(x => x.IsWeakMux && Near(x.Freq))?.Freq ?? nf;
            var names = new List<string>();
            foreach (var s0 in g)
            {
                var s = s0;
                var ch = new Channel
                {
                    Freq = freq, Bw = s.bw > 0 ? s.bw : 8_000_000, Sid = s.sid, Onid = s.onid, Tsid = s.tsid, Lcn = s.lcn, Type = s.type,
                    Scrambled = s.scrambled != 0, Name = Native.Str(s.name, 128), Provider = Native.Str(s.provider, 128),
                    HasVideo = s.type != 0x02 && s.type != 0x0a, HasAudio = true
                };
                if (ch.Sid == 0 || outl.Any(x => x.Id == ch.Id)) continue;
                outl.Add(ch);
                names.Add(ch.Name);
            }
            if (names.Count > 0)
                lines.Add(L10n.F("{0} MHz (weak signal, from the network tables): {0}", (freq / 1e6).ToString("0.0", CultureInfo.InvariantCulture), string.Join(", ", names)));
        }
        return outl;
    }

    /// DX watch: one step on the backend; re-schedules itself while the weak multiplex stays selected.
    void DxWatch(Channel ch, double lastCnr, int n)
    {
        if (CurrentId != ch.Id || Boosting) return;
        Q(() =>
        {
            if (ctx == IntPtr.Zero) return;
            Native.dvb_wait_services(ctx, 1500);
            var list = Services(ch.Freq, ch.Bw);
            Native.dvb_get_signal(ctx, out var s);
            if (s.locked == 0 && n % 8 == 7) Native.dvb_restart_acquisition(ctx);
            double spoken = lastCnr;
            bool speak = list.Count == 0 && n % 5 == 4 && s.has_signal != 0 && Math.Abs(s.cnr - lastCnr) >= 1;
            if (speak) spoken = s.cnr;
            var info = new SignalInfo { Locked = s.locked != 0, HasSignal = s.has_signal != 0, Strength = s.strength, Cnr = s.cnr, Per = s.per, Freq = s.freq, Bw = s.bw };
            UI(() =>
            {
                if (CurrentId != ch.Id) return;
                Signal = info;
                if (list.Count > 0)
                {
                    int i = Channels.ToList().FindIndex(x => x.Id == ch.Id);
                    if (i >= 0)
                    {
                        Channels.RemoveAt(i);
                        foreach (var x in list.Where(x => !Channels.Any(y => y.Id == x.Id)).Reverse()) Channels.Insert(i, x);
                        SaveChannels();
                    }
                    Say(L10n.F("{0} services found.", list.Count));
                    if (list.FirstOrDefault(x => !x.Scrambled) is { } first) Play(first);
                    return;
                }
                if (speak) Say(L10n.F("Quality {0} dB.", info.Cnr.ToString("0", CultureInfo.InvariantCulture)));
                var t = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(500) };
                t.Tick += (_, _) => { t.Stop(); DxWatch(ch, spoken, n + 1); };
                t.Start();
            });
        });
    }

    unsafe List<Channel> Services(uint freq, uint bw)
    {
        var arr = new Native.Service[128];
        int n = Native.dvb_get_services(ctx, arr, 128);
        var o = new List<Channel>();
        var tv = new HashSet<int> { 0x01, 0x11, 0x16, 0x19, 0x1f, 0x02, 0x0a };
        for (int i = 0; i < n; i++)
        {
            var s = arr[i];
            if (s.type != 0 && !tv.Contains(s.type)) continue;
            if (s.type == 0 && s.has_video == 0 && s.has_audio == 0) continue;
            var name = Native.Str(s.name, 128);
            if (name.Length == 0) name = $"{L10n.T("Program")} {s.sid}";
            o.Add(new Channel
            {
                Freq = freq, Bw = bw, Sid = s.sid, Onid = s.onid, Tsid = s.tsid, Name = name, Provider = Native.Str(s.provider, 128),
                Type = s.type, Lcn = s.lcn, Scrambled = s.scrambled != 0, HasVideo = s.has_video != 0, HasAudio = s.has_audio != 0
            });
        }
        return o;
    }

    public void AutoScan(List<ScanStep> plan, bool keepOthers)
    {
        if (DeviceState != DeviceState.Ready || Scanning) return;
        Scanning = true;
        ScanProgress = 0;
        ScanLog.Clear();
        StopRecording();
        var previous = CurrentId;
        CurrentId = null;
        PlayState = PlayState.Idle;
        cancel = false;
        Q(() =>
        {
            Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            var found = new List<Channel>();
            var scanned = new HashSet<uint>();
            var slog = new System.Text.StringBuilder();
            slog.AppendLine($"RTL TV scan log, {DateTime.Now:yyyy-MM-dd HH:mm:ss}, {plan.Count} steps, gain {(S.GainAuto ? "auto" : S.GainDb.ToString("0.0", CultureInfo.InvariantCulture) + " dB")}, bias-T {S.BiasTee}");
            slog.AppendLine("MHz      bw  lock signal strength  CNR dB  errors  services");
            for (int i = 0; i < plan.Count && !cancel; i++)
            {
                var st = plan[i];
                double prog = (double)i / Math.Max(plan.Count, 1);
                UI(() => ScanProgress = prog);
                scanned.Add(st.Freq);
                bool locked = TuneP(st.Freq, st.Bw, 2000) == 1;
                List<Channel> svcs = new();
                if (locked) { Native.dvb_wait_services(ctx, 20000); svcs = Services(st.Freq, st.Bw); }
                Native.dvb_get_signal(ctx, out var s);
                slog.AppendLine(string.Format(CultureInfo.InvariantCulture, "{0,7:0.0}  {1,2}  {2,4} {3,6} {4,7}%  {5,6:0.0}  {6,5:0}%  {7}",
                    st.Freq / 1e6, st.Bw / 1_000_000, locked ? 1 : 0, s.has_signal, s.strength, s.cnr, s.per * 100, svcs.Count));
                string? line = null;
                if (svcs.Count > 0) { found.AddRange(svcs); line = $"{st.Place}: {string.Join(", ", svcs.Select(c => c.Name))}"; }
                else if (s.has_signal != 0)
                {
                    line = L10n.F("{0} MHz: transmission found, but the signal is too weak (quality {0} dB).", st.Mhz, s.cnr.ToString("0", CultureInfo.InvariantCulture));
                    found.Add(Channel.WeakMux(st.Freq, st.Bw, s.cnr));
                }
                if (line != null) { var l = line; UI(() => { ScanLog.Add(l); Say(l); }); }
            }
            bool cancelled = cancel;
            tunedFreq = 0;
            var netLines = new List<string>();
            var netCh = NetworkChannels(found, netLines);
            if (netCh.Count > 0)
            {
                var wf = netCh.Select(x => x.Freq).ToHashSet();
                found.RemoveAll(x => x.IsWeakMux && wf.Contains(x.Freq));
                found.AddRange(netCh);
            }
            foreach (var l in netLines) { slog.AppendLine(l); var ll = l; UI(() => { ScanLog.Add(ll); Say(ll); }); }
            slog.AppendLine(cancelled ? "cancelled" : $"done, {found.Count} found");
            try { File.WriteAllText(Path.Combine(DataDir, "scan.log"), slog.ToString()); } catch { }
            UI(() =>
            {
                ScanProgress = 1;
                Scanning = false;
                FinishScan(found, scanned, keepOthers || cancelled, previous);
                var msg = cancelled ? L10n.T("Scan stopped.") : found.Count == 0 ? L10n.T("Nothing found. Check the antenna.") : L10n.F("Scan finished: {0} channels found.", found.Count);
                ScanLog.Add(msg);
                Say(msg);
            });
        });
    }

    void FinishScan(List<Channel> found, HashSet<uint> scanned, bool keepOthers, string? previous)
    {
        var favs = Channels.Where(c => c.Favorite).Select(c => c.Id).ToHashSet();
        var result = keepOthers ? Channels.Where(c => !scanned.Contains(c.Freq)).ToList() : new List<Channel>();
        var sorted = found.Select((c, i) => (c, i))
            .OrderBy(x => x.c.IsWeakMux).ThenBy(x => x.c.Lcn > 0 ? x.c.Lcn : int.MaxValue).ThenBy(x => x.c.IsRadio).ThenBy(x => x.i).Select(x => x.c);
        foreach (var ch in sorted)
        {
            if (result.Any(r => r.Id == ch.Id)) continue;
            if (favs.Contains(ch.Id)) ch.Favorite = true;
            result.Add(ch);
        }
        if (!keepOthers || found.Count > 0 || Channels.Count == 0)
        {
            Channels.Clear();
            foreach (var c in result) Channels.Add(c);
            SaveChannels();
        }
        if (previous != null && Channels.FirstOrDefault(c => c.Id == previous) is { } p) Play(p);
        else if (Channels.Count > 0) Play(Channels[0]);
    }

    public void CancelScan() => cancel = true;

    // ---- radio-style manual tuner ----
    public void SetTunerPlan(List<ScanStep> plan)
    {
        var curFreq = TunerStep?.Freq ?? 0;
        TunerPlan = plan;
        int i = plan.FindIndex(s => s.Freq == curFreq);
        TunerIndex = i >= 0 ? i : 0;
    }

    public void TunerStepBy(int dir)
    {
        if (TunerPlan.Count == 0) return;
        TunerGo(((TunerIndex + dir) % TunerPlan.Count + TunerPlan.Count) % TunerPlan.Count);
    }

    public void TunerGo(int index)
    {
        if (DeviceState != DeviceState.Ready || TunerPlan.Count == 0 || Scanning) return;
        TunerIndex = Math.Clamp(index, 0, TunerPlan.Count - 1);
        TunerTune(TunerPlan[TunerIndex], 2500);
    }

    public void TunerExact(double mhz, int bwMHz)
    {
        if (DeviceState != DeviceState.Ready || Scanning) return;
        TunerTune(new ScanStep(mhz.ToString("0.000", CultureInfo.InvariantCulture), (uint)Math.Round(mhz * 1e6), (uint)(bwMHz * 1_000_000)), 3000);
    }

    void TunerTune(ScanStep st, int timeout)
    {
        int g = Bump();
        TunerSeeking = false;
        TunerBegin();
        Q(() =>
        {
            if (g != gen || ctx == IntPtr.Zero) return;
            bool locked = TuneP(st.Freq, st.Bw, timeout) == 1;
            tunedFreq = st.Freq; tunedBw = st.Bw;
            TunerProbe(st, locked, g);
        });
    }

    public void TunerSeek(int dir)
    {
        if (DeviceState != DeviceState.Ready || TunerPlan.Count == 0 || Scanning) return;
        int g = Bump();
        var plan = TunerPlan;
        int start = TunerIndex;
        TunerSeeking = true;
        TunerBegin();
        ManualMessage = L10n.T("Searching") + "…";
        Q(() =>
        {
            if (ctx == IntPtr.Zero) return;
            int i = start;
            for (int k = 0; k < plan.Count; k++)
            {
                if (g != gen) return;
                i = ((i + dir) % plan.Count + plan.Count) % plan.Count;
                int idx = i;
                UI(() => { if (g == gen) TunerIndex = idx; });
                var st = plan[i];
                bool locked = TuneP(st.Freq, st.Bw, 1500) == 1;
                tunedFreq = st.Freq; tunedBw = st.Bw;
                Native.dvb_get_signal(ctx, out var s);
                if (locked || s.has_signal != 0) { TunerProbe(st, locked, g); return; }
            }
            UI(() =>
            {
                if (g != gen) return;
                TunerSeeking = false;
                ManualMessage = L10n.T("Nothing found. Check the antenna.");
                TunerAnnounce(ManualMessage);
            });
        });
    }

    public void TunerStop() { Bump(); TunerSeeking = false; }

    void TunerBegin()
    {
        StopRecording();
        ManualServices.Clear();
        ManualMessage = L10n.T("Tuning…");
        if (CurrentId != null) StopPlayback();
        PreviewChannel = null;
    }

    void TunerProbe(ScanStep st, bool locked, int g)
    {
        var list = new List<Channel>();
        if (locked) { Native.dvb_wait_services(ctx, 15000); list = Services(st.Freq, st.Bw); }
        Native.dvb_get_signal(ctx, out var s);
        UI(() =>
        {
            if (g != gen) return;
            TunerSeeking = false;
            ManualServices.Clear();
            foreach (var c in list) ManualServices.Add(c);
            string msg;
            if (list.Count > 0) msg = $"{st.Place}: {string.Join(", ", list.Select(c => c.Name))}. " + L10n.F("{0} services found.", list.Count);
            else if (s.has_signal != 0) msg = $"{st.Place}: " + L10n.F("{0} MHz: transmission found, but the signal is too weak (quality {0} dB).", st.Mhz, s.cnr.ToString("0", CultureInfo.InvariantCulture));
            else msg = $"{st.Place}: {L10n.T("No signal")}";
            ManualMessage = msg;
            TunerAnnounce(msg);
            var first = list.FirstOrDefault(c => !c.Scrambled && !c.IsRadio) ?? list.FirstOrDefault(c => !c.Scrambled);
            if (first != null) Preview(first);
        });
    }

    void TunerAnnounce(string text) => Say(text, TunerSpeak);

    public void Preview(Channel ch) { PreviewChannel = ch; Play(ch, preview: true); }
    public bool IsSaved(Channel ch) => Channels.Any(c => c.Id == ch.Id);
    public void SaveChannel(Channel ch)
    {
        if (!IsSaved(ch)) { Channels.Add(ch); SaveChannels(); }
        if (PreviewChannel?.Id == ch.Id) { PreviewChannel = null; S.LastChannel = ch.Id; SaveSettings(); }
    }

    // ---- device report ----
    public void MakeDeviceReport(Action<string> done)
    {
        bool wasOpen = DeviceState == DeviceState.Ready;
        StopRecording();
        CurrentId = null;
        PlayState = PlayState.Idle;
        var ver = typeof(Engine).Assembly.GetName().Version?.ToString(3) ?? "?";
        Q(() =>
        {
            if (ctx != IntPtr.Zero) Native.dvb_select_service(ctx, -1, IntPtr.Zero, IntPtr.Zero);
            if (player != IntPtr.Zero) { Native.player_destroy(player); player = IntPtr.Zero; }
            if (ctx != IntPtr.Zero) { Native.dvb_close(ctx); ctx = IntPtr.Zero; }
            tunedFreq = 0;
            var sb = new System.Text.StringBuilder();
            sb.AppendLine($"RTL TV {ver}, {RuntimeInformation.OSDescription}, {RuntimeInformation.OSArchitecture}");
            sb.AppendLine($"UsbDk installed: {UsbDkInstalled()}");
            foreach (var mode in UsbDkInstalled() ? new[] { 0, 1 } : new[] { 0 })
            {
                Native.dvb_set_usbdk(mode);
                var buf = new byte[256 * 1024];
                int n = Native.dvb_device_report(buf, (nuint)buf.Length);
                sb.AppendLine($"--- backend: {(mode == 1 ? "UsbDk" : "WinUSB")} ---");
                sb.AppendLine(System.Text.Encoding.UTF8.GetString(buf, 0, Math.Max(0, n)));
            }
            try { sb.AppendLine("--- driver installation log ---"); sb.AppendLine(File.ReadAllText(DriverLogPath)); } catch { sb.AppendLine("(none)"); }
            sb.AppendLine(SetupDriverLog());
            try { sb.AppendLine("--- last scan ---"); sb.AppendLine(File.ReadAllText(Path.Combine(DataDir, "scan.log"))); } catch { sb.AppendLine("(no scan yet)"); }
            sb.AppendLine("--- Windows USB devices (PnP) ---");
            sb.AppendLine(PnpList());
            try
            {
                var log = File.ReadAllLines(Path.Combine(DataDir, "log.txt"));
                sb.AppendLine("--- log (last 40 lines) ---");
                foreach (var l in log.Skip(Math.Max(0, log.Length - 40))) sb.AppendLine(l);
            }
            catch { }
            var text = sb.ToString();
            UI(() =>
            {
                DeviceReport = text;
                try { Clipboard.SetText(text); } catch { }
                Say(L10n.T("Device report copied to the clipboard."));
                done(text);
                if (wasOpen || DeviceState != DeviceState.Ready) OpenDevice();
            });
        });
    }

    static string PnpList()
    {
        try
        {
            var psi = new System.Diagnostics.ProcessStartInfo("pnputil.exe", "/enum-devices /connected /drivers")
            { RedirectStandardOutput = true, UseShellExecute = false, CreateNoWindow = true };
            using var p = System.Diagnostics.Process.Start(psi);
            var o = p?.StandardOutput.ReadToEnd() ?? "";
            p?.WaitForExit(15000);
            // keep only USB devices
            var blocks = o.Replace("\r", "").Split("\n\n");
            return string.Join("\n\n", blocks.Where(b => b.Contains("USB\\VID_", StringComparison.OrdinalIgnoreCase)));
        }
        catch (Exception e) { return e.Message; }
    }
}
