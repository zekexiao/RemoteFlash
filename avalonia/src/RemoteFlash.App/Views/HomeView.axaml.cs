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

    private async void CopyShareLink_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.ShareLink);

    private async void PasteShareLink_Click(object? sender, RoutedEventArgs e)
    {
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        var text = await clipboard.TryGetTextAsync();
        if (string.IsNullOrEmpty(text))
        {
            Vm?.ReportStatus("本机剪贴板没有文本");
            return;
        }
        if (Vm is null || !Vm.ApplyShareLink(text))
            Vm?.ReportStatus("剪贴板不是 RemoteFlash 分享链接");
    }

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
