using System.Runtime.InteropServices;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;
using RemoteFlash.App.Views;

namespace RemoteFlash.Desktop;

// Desktop native video surfaces (HWND, NSView/CALayer, X11 child window) are
// composited above normal Avalonia controls in the same top-level window.
// Hosting SessionHudView in a small owned, borderless, transparent,
// click-through window keeps the FPS-monitor HUD floating above the remote
// picture without stealing focus or intercepting pointer input.
public sealed class DesktopSessionHudOverlay : ISessionHudOverlay
{
    private const int MarginDip = 12;

    // Win32 click-through constants.
    private const int GwlExStyle = -20;
    private const int GwlWndProc = -4;
    private const uint WmNcHitTest = 0x0084;
    private const uint WmMouseActivate = 0x0021;
    private const int HtTransparent = -1;
    private const int MaNoActivate = 3;
    private const long WsExTransparent = 0x00000020;
    private const long WsExToolWindow = 0x00000080;
    private const long WsExNoActivate = 0x08000000;
    private const uint SwpNoSize = 0x0001;
    private const uint SwpNoMove = 0x0002;
    private const uint SwpNoZOrder = 0x0004;
    private const uint SwpFrameChanged = 0x0020;

    // X11 SHAPE input-passthrough constants.
    private const int XShapeSet = 0;
    private const int XShapeInput = 2;
    private const int XYxBanded = 3;

    private readonly Window _owner;
    private readonly Window _window;
    private readonly SessionHudView _hudView;
    private WindowProc? _wndProc;
    private IntPtr _handle;
    private IntPtr _previousWndProc;
    private bool _clickThroughReady;
    private bool _disposed;

    public DesktopSessionHudOverlay(Window owner)
    {
        _owner = owner;
        _hudView = new SessionHudView { DataContext = SessionHudState.Empty };
        _window = new Window
        {
            Content = _hudView,
            WindowDecorations = WindowDecorations.None,
            ShowInTaskbar = false,
            ShowActivated = false,
            CanResize = false,
            Topmost = false,
            Background = Brushes.Transparent,
            TransparencyBackgroundFallback = new SolidColorBrush(Color.Parse("#0D1017")),
            TransparencyLevelHint = [WindowTransparencyLevel.Transparent],
            WindowStartupLocation = WindowStartupLocation.Manual,
            SizeToContent = SizeToContent.WidthAndHeight,
            IsHitTestVisible = false,
            Focusable = false,
        };
        _window.Opened += (_, _) => ApplyClickThrough();
        ApplyClickThrough();
    }

    public void Update(SessionHudState state, bool visible, Rect videoScreenRect, double scaling)
    {
        if (_disposed)
            return;
        if (!visible || videoScreenRect.Width < 1 || videoScreenRect.Height < 1)
        {
            Hide();
            return;
        }

        _hudView.DataContext = state;
        ApplyClickThrough();
        if (!_window.IsVisible)
        {
            try
            {
                _window.Show(_owner);
            }
            catch (Exception)
            {
                return;
            }
            ApplyClickThrough();
        }

        var margin = (int)Math.Round(MarginDip * Math.Max(0.5, scaling));
        var target = new PixelPoint(
            (int)Math.Round(videoScreenRect.X) + margin,
            (int)Math.Round(videoScreenRect.Y) + margin);
        if (_window.Position != target)
            _window.Position = target;
    }

    public void Hide()
    {
        if (!_disposed && _window.IsVisible)
            _window.Hide();
    }

    public void Dispose()
    {
        if (_disposed)
            return;
        _disposed = true;
        if (OperatingSystem.IsWindows() && _previousWndProc != IntPtr.Zero)
        {
            SetWindowLongPtr(_handle, GwlWndProc, _previousWndProc);
            _previousWndProc = IntPtr.Zero;
            _wndProc = null;
        }
        try
        {
            _window.Close();
        }
        catch (InvalidOperationException)
        {
        }
    }

    private void ApplyClickThrough()
    {
        if (_disposed)
            return;
        var handle = _window.TryGetPlatformHandle()?.Handle ?? IntPtr.Zero;
        if (handle == IntPtr.Zero)
            return;
        if (handle != _handle)
        {
            _handle = handle;
            _previousWndProc = IntPtr.Zero;
            _wndProc = null;
            _clickThroughReady = false;
        }
        if (_clickThroughReady)
            return;

        if (OperatingSystem.IsWindows())
            ApplyWindowsClickThrough(handle);
        else if (OperatingSystem.IsMacOS())
            ApplyMacClickThrough(handle);
        else if (OperatingSystem.IsLinux())
            ApplyX11ClickThrough(handle);
    }

    private void ApplyWindowsClickThrough(IntPtr handle)
    {
        var style = GetWindowLongPtr(handle, GwlExStyle).ToInt64();
        var wanted = style | WsExTransparent | WsExToolWindow | WsExNoActivate;
        if (wanted != style)
            SetWindowLongPtr(handle, GwlExStyle, new IntPtr(wanted));
        if (_previousWndProc == IntPtr.Zero)
        {
            _wndProc = WndProc;
            _previousWndProc =
                SetWindowLongPtr(handle, GwlWndProc, Marshal.GetFunctionPointerForDelegate(_wndProc));
            if (_previousWndProc == IntPtr.Zero)
            {
                _wndProc = null;
                return;
            }
        }
        SetWindowPos(handle, IntPtr.Zero, 0, 0, 0, 0,
                     SwpNoSize | SwpNoMove | SwpNoZOrder | SwpFrameChanged);
        _clickThroughReady = true;
    }

    private void ApplyMacClickThrough(IntPtr handle)
    {
        objc_msgSend_bool(handle, sel_registerName("setIgnoresMouseEvents:"), 1);
        objc_msgSend_bool(handle, sel_registerName("setHasShadow:"), 0);
        objc_msgSend_bool(handle, sel_registerName("setOpaque:"), 0);
        _clickThroughReady = true;
    }

    private void ApplyX11ClickThrough(IntPtr handle)
    {
        try
        {
            var display = XOpenDisplay(IntPtr.Zero);
            if (display == IntPtr.Zero)
                return;
            try
            {
                XShapeCombineRectangles(display, (nuint)handle, XShapeInput, 0, 0, IntPtr.Zero, 0, XShapeSet, XYxBanded);
                XFlush(display);
                _clickThroughReady = true;
            }
            finally
            {
                XCloseDisplay(display);
            }
        }
        catch (DllNotFoundException)
        {
            _clickThroughReady = true;
        }
        catch (EntryPointNotFoundException)
        {
            _clickThroughReady = true;
        }
    }

    private IntPtr WndProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam)
    {
        if (message == WmNcHitTest)
            return new IntPtr(HtTransparent);
        if (message == WmMouseActivate)
            return new IntPtr(MaNoActivate);
        return CallWindowProc(_previousWndProc, hwnd, message, wParam, lParam);
    }

    private delegate IntPtr WindowProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern IntPtr CallWindowProc(IntPtr previous, IntPtr hwnd, uint message, IntPtr wParam,
                                                IntPtr lParam);

    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")]
    private static extern IntPtr GetWindowLongPtr(IntPtr hwnd, int index);

    [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW")]
    private static extern IntPtr SetWindowLongPtr(IntPtr hwnd, int index, IntPtr value);

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowPos(IntPtr hwnd, IntPtr insertAfter, int x, int y, int width, int height,
                                           uint flags);

    [DllImport("/usr/lib/libobjc.A.dylib")]
    private static extern IntPtr sel_registerName(string name);

    [DllImport("/usr/lib/libobjc.A.dylib", EntryPoint = "objc_msgSend")]
    private static extern void objc_msgSend_bool(IntPtr receiver, IntPtr selector, byte value);

    [DllImport("libX11.so.6")]
    private static extern IntPtr XOpenDisplay(IntPtr displayName);

    [DllImport("libX11.so.6")]
    private static extern int XFlush(IntPtr display);

    [DllImport("libX11.so.6")]
    private static extern int XCloseDisplay(IntPtr display);

    [DllImport("libXext.so.6")]
    private static extern void XShapeCombineRectangles(IntPtr display, nuint dest, int destKind,
                                                       int xOff, int yOff, IntPtr rectangles, int nRects,
                                                       int op, int ordering);
}
