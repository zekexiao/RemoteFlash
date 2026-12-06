using System.Runtime.InteropServices;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using RemoteFlash.App.Controls;
using RemoteFlash.App.Services;

namespace RemoteFlash.Desktop;

// Avalonia cannot draw above the native child HWND that hosts the D3D11
// video surface. The desktop head therefore puts the remote pointer in a
// separate owner window: it tracks the video area, is click-through and does
// not activate, and renders the same CursorOverlay control as Android.
public sealed class DesktopCursorOverlay : ICursorOverlay
{
    private const int GwlExStyle = -20;
    private const int GwlWndProc = -4;
    private const int WmNcHitTest = 0x0084;
    private const int HtTransparent = -1;
    private const long WsExTransparent = 0x00000020;
    private const long WsExToolWindow = 0x00000080;
    private const long WsExNoActivate = 0x08000000;
    private const uint SwpNoSize = 0x0001;
    private const uint SwpNoMove = 0x0002;
    private const uint SwpNoZOrder = 0x0004;
    private const uint SwpFrameChanged = 0x0020;

    private readonly Window _owner;
    private readonly Window _window;
    private readonly CursorOverlay _overlay;
    private WindowProc? _wndProc;
    private IntPtr _handle;
    private IntPtr _previousWndProc;
    private bool _disposed;

    public DesktopCursorOverlay(Window owner)
    {
        _owner = owner;
        _overlay = new CursorOverlay { IsHitTestVisible = false };
        _window = new Window
        {
            Content = _overlay,
            WindowDecorations = WindowDecorations.None,
            ShowInTaskbar = false,
            ShowActivated = false,
            CanResize = false,
            Topmost = false,
            Background = Brushes.Transparent,
            TransparencyLevelHint = [WindowTransparencyLevel.Transparent],
            WindowStartupLocation = WindowStartupLocation.Manual,
            IsHitTestVisible = false,
            Focusable = false,
            Width = 1,
            Height = 1,
        };
        _window.Opened += (_, _) => ApplyClickThrough();
    }

    public void Update(double x, double y, bool visible, int shape, int videoWidth, int videoHeight,
                       Rect screenRect, double scaling)
    {
        if (_disposed)
            return;
        if (!visible || screenRect.Width < 1 || screenRect.Height < 1)
        {
            Hide();
            return;
        }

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
        }
        _window.Position = new PixelPoint((int)Math.Round(screenRect.X), (int)Math.Round(screenRect.Y));
        _window.Width = Math.Max(1, screenRect.Width / Math.Max(0.1, scaling));
        _window.Height = Math.Max(1, screenRect.Height / Math.Max(0.1, scaling));
        _overlay.Update(x, y, true, shape, videoWidth, videoHeight);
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
        // Restore the original window proc while the handle still exists;
        // closing the window tears down the HWND.
        if (_previousWndProc != IntPtr.Zero)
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
        var handle = _window.TryGetPlatformHandle()?.Handle ?? IntPtr.Zero;
        if (handle == IntPtr.Zero)
            return;
        var style = GetWindowLongPtr(handle, GwlExStyle).ToInt64();
        style |= WsExTransparent | WsExToolWindow | WsExNoActivate;
        SetWindowLongPtr(handle, GwlExStyle, new IntPtr(style));
        // WS_EX_TRANSPARENT alone is not always enough for a layered window
        // that sits above the main window: report HTTRANSPARENT from the hit
        // test so every pointer message reaches Avalonia underneath.
        if (_previousWndProc == IntPtr.Zero)
        {
            _handle = handle;
            _wndProc = WndProc;
            _previousWndProc =
                SetWindowLongPtr(handle, GwlWndProc, Marshal.GetFunctionPointerForDelegate(_wndProc));
        }
        SetWindowPos(handle, IntPtr.Zero, 0, 0, 0, 0,
                     SwpNoSize | SwpNoMove | SwpNoZOrder | SwpFrameChanged);
    }

    private IntPtr WndProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam)
    {
        if (message == WmNcHitTest)
            return new IntPtr(HtTransparent);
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
}
