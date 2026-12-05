using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Threading;
using RemoteFlash.App;
using RemoteFlash.App.Services;
using RemoteFlash.App.Views;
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

        // Credentials in control.json are DPAPI-protected on the desktop head;
        // Android installs its Keystore implementation in MainActivity.
        SecretStore.Current = new DpapiSecretStore();
        // The native session writes decoded NV12 frames into a child HWND that
        // Avalonia's NativeControlHost places behind the shared UI.
        VideoHostFactory.Create = session => new DesktopVideoHost(session);
        SingleInstance.StartServer(() => Dispatcher.UIThread.Post(() =>
        {
            if (Application.Current?.ApplicationLifetime is IClassicDesktopStyleApplicationLifetime
                { MainWindow: MainWindow window })
            {
                window.ShowFromTray();
            }
        }));
        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp() => AppBuilder.Configure<RfApp>()
        .UsePlatformDetect()
        .LogToTrace();
}
