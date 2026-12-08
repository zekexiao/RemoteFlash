using Avalonia.Controls;
using Avalonia.Platform;
using RemoteFlash.Native;

namespace RemoteFlash.Desktop;

// X11 counterpart of DesktopVideoHost. The native presenter draws into a
// child window that selects no input events, so pointer events propagate to
// Avalonia's window underneath and the shared SessionView forwards them. The
// remote pointer is composited by the native presenter (see
// LinuxCursorOverlay). Wayland sessions run this through XWayland.
public sealed class LinuxVideoHost : NativeControlHost, IDisposable
{
    private readonly SessionController _session;
    private bool _disposed;

    public LinuxVideoHost(SessionController session)
    {
        _session = session;
        Focusable = false;
    }

    protected override IPlatformHandle CreateNativeControlCore(IPlatformHandle parent)
    {
        var window = X11VideoWindow.Create(parent.Handle);
        if (window == IntPtr.Zero)
            return base.CreateNativeControlCore(parent);
        _session.AttachDesktopWindow(window);
        return new PlatformHandle(window, "XID");
    }

    protected override void DestroyNativeControlCore(IPlatformHandle control)
    {
        _session.AttachDesktopWindow(IntPtr.Zero);
        if (control.HandleDescriptor == "XID")
            X11VideoWindow.Destroy(control.Handle);
        else
            base.DestroyNativeControlCore(control);
    }

    public void Dispose()
    {
        if (_disposed)
            return;
        _disposed = true;
        _session.AttachDesktopWindow(IntPtr.Zero);
    }
}
