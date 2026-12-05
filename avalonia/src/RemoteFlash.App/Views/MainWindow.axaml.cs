using Avalonia.Controls;

namespace RemoteFlash.App.Views;

public partial class MainWindow : Window
{
    private bool _exitRequested;

    public MainWindow()
    {
        InitializeComponent();
    }

    protected override void OnClosing(WindowClosingEventArgs e)
    {
        if (!_exitRequested && OperatingSystem.IsWindows())
        {
            // Close keeps the share/session alive; the tray owns the real exit.
            e.Cancel = true;
            Hide();
            return;
        }
        base.OnClosing(e);
    }

    public void ShowFromTray()
    {
        Show();
        WindowState = WindowState.Normal;
        Activate();
    }

    public void RequestExit()
    {
        _exitRequested = true;
        DesktopTray.Detach();
        Close();
    }
}
