using System.Runtime.InteropServices;
using Avalonia.Controls;
using Avalonia.Platform;
using RemoteFlash.Native;

namespace RemoteFlash.Desktop;

// Hosts the CoreAnimation video layer in an NSView supplied by Avalonia's
// NativeControlHost attachment. The native view overrides hit-testing to pass
// every click through, so mouse and keyboard stay with the shared SessionView.
public sealed class MacVideoHost : NativeControlHost, IDisposable
{
    private readonly SessionController _session;
    private bool _disposed;

    public MacVideoHost(SessionController session)
    {
        _session = session;
        Focusable = false;
    }

    protected override IPlatformHandle CreateNativeControlCore(IPlatformHandle parent)
    {
        if (!OperatingSystem.IsMacOS())
            throw new PlatformNotSupportedException("The macOS video host requires AppKit");
        var view = rf_mac_create_video_view(parent.Handle);
        if (view == IntPtr.Zero)
            throw new InvalidOperationException("rf_mac_create_video_view failed");
        _session.AttachDesktopWindow(view);
        return new PlatformHandle(view, "NSView");
    }

    protected override void DestroyNativeControlCore(IPlatformHandle control)
    {
        _session.AttachDesktopWindow(IntPtr.Zero);
        rf_mac_destroy_video_view(control.Handle);
    }

    public void Dispose()
    {
        if (_disposed)
            return;
        _disposed = true;
        _session.AttachDesktopWindow(IntPtr.Zero);
    }

    [DllImport("remoteflash_ffi")]
    private static extern IntPtr rf_mac_create_video_view(IntPtr parent);

    [DllImport("remoteflash_ffi")]
    private static extern void rf_mac_destroy_video_view(IntPtr view);
}
