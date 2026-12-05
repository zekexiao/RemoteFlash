using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class HomeView : UserControl
{
    public HomeView()
    {
        InitializeComponent();
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    private async void CopyPassword_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.SharePassword);

    private async void CopyDeviceId_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.HostDeviceId);

    private async void CopyFingerprint_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.HostFingerprint);

    private async Task CopyAsync(string? text)
    {
        if (string.IsNullOrEmpty(text))
            return;
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        await clipboard.SetTextAsync(text);
        Vm?.ReportStatus("已复制到本机剪贴板");
    }

    private void ConnectRecent_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is Button { DataContext: RecentConnection recent })
            Vm?.ConnectRecentCommand.Execute(recent);
    }
}
