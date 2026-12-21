using System.Runtime.InteropServices;
using System.Text;

namespace RTLTV;

/// P/Invoke bindings for rtltvcore.dll (dvbcore + player + device report).
internal static unsafe class Native
{
    const string Dll = "rtltvcore.dll";

    [StructLayout(LayoutKind.Sequential)]
    /// channel of another multiplex from the network tables (layout = dvb_netsvc)
    public struct NetSvc
    {
        public uint freq, bw;
        public ushort sid, onid, tsid;
        public int lcn, type, scrambled;
        public fixed byte name[128];
        public fixed byte provider[128];
    }
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_get_network(IntPtr c, [Out] NetSvc[] o, int max);

    public struct DevInfo
    {
        public int index;
        public fixed byte name[128];
        public fixed byte manufacturer[128];
        public fixed byte product[128];
        public fixed byte serial[64];
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Signal
    {
        public int locked, has_signal, strength;
        public double cnr, per;
        public int ber;
        public fixed byte modulation[8];
        public fixed byte code_rate[8];
        public fixed byte guard[8];
        public fixed byte fft[4];
        public uint freq, bw;
        public ulong packets;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Service
    {
        public ushort sid, onid, tsid;
        public int lcn, type, scrambled, has_video, has_audio;
        public fixed byte name[128];
        public fixed byte provider[128];
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Event
    {
        public ushort onid, tsid, sid, event_id;
        public long start;
        public int duration, content, rating;
        public IntPtr title, text;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Track
    {
        public int index, pid, kind;
        public fixed byte codec[32];
        public fixed byte lang[8];
        public int channels, audio_description, width, height;
    }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate void PlayerEventCb(int ev, IntPtr user);

    public const int EV_STREAMS = 1, EV_FIRST_VIDEO = 2, EV_FIRST_AUDIO = 3, EV_OPEN_FAILED = 4, EV_NO_DATA = 5, EV_DATA_BACK = 6;

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_list_devices([Out] DevInfo[] outp, int max);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_set_usbdk(int on);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr dvb_open(int index, int gain, int bias, byte[] err, nuint errlen);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_close(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_is_alive(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_set_gain(IntPtr c, int gain);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_set_bias_tee(IntPtr c, int on);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_tune(IntPtr c, uint freq, uint bw, int timeoutMs);

    /// per-multiplex receiver settings found by dvb_boost (layout = dvb_tuning in dvbcore.h)
    [StructLayout(LayoutKind.Sequential)]
    public struct Tuning
    {
        public int valid, lna, mix, vga, lo, lpf, filtcal, hpf, filtgain, imrph, imrgn, dagc, trkp, trki, crthd;
        public int inc, cci, aci, lg3;
        public double cnr_before, per_before, cnr_after, per_after;
    }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate void BoostCb(IntPtr user, int percent);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_set_tuning(IntPtr c, ref Tuning t);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, EntryPoint = "dvb_set_tuning")] public static extern void dvb_clear_tuning(IntPtr c, IntPtr zero);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_boost(IntPtr c, uint freq, uint bw, out Tuning t, IntPtr cancel, BoostCb cb, IntPtr user);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_get_ppm(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_set_ppm(IntPtr c, int ppm);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_calibrate_ppm(IntPtr c, uint freq, uint bw, out int ppm, IntPtr cancel, BoostCb cb, IntPtr user);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_get_signal(IntPtr c, out Signal s);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_restart_acquisition(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_wait_services(IntPtr c, int timeoutMs);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_get_services(IntPtr c, [Out] Service[] outp, int max);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_select_service(IntPtr c, int sid, IntPtr cb, IntPtr user);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_record_start(IntPtr c, byte[] utf8Path);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_record_stop(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern uint dvb_epg_version(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern uint dvb_epg_sections(IntPtr c);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_epg_snapshot(IntPtr c, out IntPtr events);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void dvb_epg_free(IntPtr events, int n);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_device_report(byte[] outp, nuint cap);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int dvb_find_rtl_usb([Out] ushort[] vid, [Out] ushort[] pid, int max);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr player_create(IntPtr vcb, PlayerEventCb ecb, IntPtr user);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_destroy(IntPtr p);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_set_window(IntPtr p, IntPtr hwnd);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_set_volume(IntPtr p, float v);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_set_deinterlace(IntPtr p, int on);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_set_subtitles(IntPtr p, int on);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_set_audio_language(IntPtr p, byte[] lang);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int player_get_tracks(IntPtr p, [Out] Track[] outp, int max);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_select_audio(IntPtr p, int idx);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_select_subtitle(IntPtr p, int idx);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int player_current_audio(IntPtr p);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int player_current_subtitle(IntPtr p);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void player_video_info(IntPtr p, out int w, out int h, IntPtr fps, out int interlaced);

    static IntPtr feedPtr;
    /// Address of the native player_feed (passed as the TS callback, no managed hop).
    public static IntPtr PlayerFeed
    {
        get
        {
            if (feedPtr == IntPtr.Zero)
            {
                var h = NativeLibrary.Load(Dll, typeof(Native).Assembly, null);
                feedPtr = NativeLibrary.GetExport(h, "player_feed");
            }
            return feedPtr;
        }
    }

    public static string Str(byte* p, int max)
    {
        int n = 0;
        while (n < max && p[n] != 0) n++;
        return Encoding.UTF8.GetString(p, n);
    }

    public static byte[] Utf8Z(string s) => Encoding.UTF8.GetBytes(s + "\0");
    public static string FromUtf8(IntPtr p) => p == IntPtr.Zero ? "" : Marshal.PtrToStringUTF8(p) ?? "";
}
