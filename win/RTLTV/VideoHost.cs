using System.Runtime.InteropServices;
using System.Windows.Interop;

namespace RTLTV;

/// A native child window the player draws video into (GDI blit from the native video thread).
public sealed class VideoHost : HwndHost
{
    const int WS_CHILD = 0x40000000, WS_VISIBLE = 0x10000000, WS_CLIPSIBLINGS = 0x04000000, SS_BLACKRECT = 0x4;

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr CreateWindowEx(int exStyle, string cls, string name, int style, int x, int y, int w, int h,
        IntPtr parent, IntPtr menu, IntPtr inst, IntPtr param);
    [DllImport("user32.dll")] static extern bool DestroyWindow(IntPtr h);

    public IntPtr Hwnd { get; private set; }
    public event Action<IntPtr>? Created;

    protected override HandleRef BuildWindowCore(HandleRef parent)
    {
        Hwnd = CreateWindowEx(0, "static", "", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_BLACKRECT, 0, 0, 16, 16,
            parent.Handle, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        Created?.Invoke(Hwnd);
        return new HandleRef(this, Hwnd);
    }

    protected override void DestroyWindowCore(HandleRef hwnd)
    {
        DestroyWindow(hwnd.Handle);
        Hwnd = IntPtr.Zero;
    }
}
