using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Threading;
using RemoteFlash.App;
using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;
using RemoteFlash.App.Views;
using System.Net.NetworkInformation;
using RfApp = RemoteFlash.App.App;

namespace RemoteFlash.Desktop;

internal static class Program
{
    [STAThread]
    public static void Main(string[] args)
    {
        // A UAC helper re-runs this executable with the start line. It must not
        // touch the single-instance mutex or create a second Avalonia app.
        if (ServiceElevationHelper.TryRun(args))
            return;

        if (!SingleInstance.TryAcquire())
        {
            for (var i = 0; i < 10 && !SingleInstance.SignalExisting(); ++i)
                Thread.Sleep(200);
            return;
        }

        if (OperatingSystem.IsLinux())
        {
            // Credentials in control.json are sealed with a per-user key file;
            // without it the store stays uninstalled and blobs are left alone.
            var secrets = new LinuxSecretStore();
            if (secrets.Ready)
                SecretStore.Current = secrets;
            // The native presenter draws the remote pointer into the X11 video
            // window and decodes into a child window of the NativeControlHost.
            PlatformFeatures.CursorOverlayFactory = _ => new LinuxCursorOverlay();
            VideoHostFactory.Create = session => new LinuxVideoHost(session);
        }
        else
        {
            // Credentials in control.json are DPAPI-protected on the desktop head;
            // Android installs its Keystore implementation in
            // RemoteFlashApplication, before the shared view model is built.
            SecretStore.Current = new DpapiSecretStore();
            // The native video surface covers Avalonia controls; host the remote
            // pointer in a click-through owner window above it.
            PlatformFeatures.CursorOverlayFactory = window => new DesktopCursorOverlay(window);

            // The native session writes decoded NV12 frames into a child HWND that
            // Avalonia's NativeControlHost places behind the shared UI.
            VideoHostFactory.Create = session => new DesktopVideoHost(session);
        }
        SingleInstance.StartServer(() => Dispatcher.UIThread.Post(() =>
        {
            if (Application.Current?.ApplicationLifetime is IClassicDesktopStyleApplicationLifetime
                { MainWindow: MainWindow window })
            {
                window.ShowFromTray();
            }
        }));

        // Interface changes (Wi-Fi/Ethernet/VPN) must re-probe paths and
        // rebind UDP. Android gets the same callback from ConnectivityManager.
        NetworkChange.NetworkAddressChanged += (_, _) => MainViewModel.Current?.NotifyNetworkChanged();
        NetworkChange.NetworkAvailabilityChanged += (_, _) => MainViewModel.Current?.NotifyNetworkChanged();

        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp() => AppBuilder.Configure<RfApp>()
        .UsePlatformDetect()
        .LogToTrace();
}
