using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class ShareView : UserControl
{
    public ShareView()
    {
        InitializeComponent();
    }

    private SharingViewModel? Vm => DataContext as SharingViewModel;

    private void GoSettings_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is { } vm)
            vm.Main.SelectedTabIndex = 2;
    }

    private async void CopyPassword_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.SharePassword, "访问密码");

    private async void CopyDeviceId_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.HostDeviceId, "设备 ID");

    private async void CopyFingerprint_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.HostFingerprint, "主机指纹");

    private async void CopyShareLink_Click(object? sender, RoutedEventArgs e) =>
        await CopyAsync(Vm?.ShareLink, "分享链接");

    private async Task CopyAsync(string? text, string what)
    {
        if (string.IsNullOrEmpty(text))
            return;
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        await clipboard.SetTextAsync(text);
        Vm?.Main.RemoteSession.ReportStatus($"已复制{what}");
    }
}
