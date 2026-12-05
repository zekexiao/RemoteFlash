using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class AccountView : UserControl
{
    public AccountView()
    {
        InitializeComponent();
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    private void ConnectDevice_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is Button { DataContext: AccountDevice device })
            Vm?.ConnectAccountDeviceCommand.Execute(device);
    }

    private void ForgetPassword_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is Button { DataContext: AccountDevice device })
            Vm?.ForgetAccountDevicePasswordCommand.Execute(device);
    }

    private async void CopyMasterRegistration_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var link = vm.GetMasterRegistrationLink();
        if (link.Length == 0)
        {
            vm.MasterRegistrationStatus = "请先填写有效的 Master 地址";
            return;
        }
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        await clipboard.SetTextAsync(link);
        vm.MasterRegistrationStatus = "Master 注册串已复制到本机剪贴板";
    }

    private async void PasteMasterRegistration_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        var text = await clipboard.TryGetTextAsync();
        if (string.IsNullOrWhiteSpace(text))
        {
            vm.MasterRegistrationStatus = "本机剪贴板没有文本";
            return;
        }
        vm.MasterRegistrationInput = text;
        vm.ApplyMasterRegistration(text);
    }

    private async void ShareDevice_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is not Button { DataContext: AccountDevice device } || Vm is not { } vm)
            return;
        if (TopLevel.GetTopLevel(this) is not Window window)
            return;
        var result = await ShareDeviceDialog.ShowAsync(window, device.DeviceId);
        if (result is not null)
            await vm.ShareAccountDeviceAsync(device, result.Email, result.Permission);
    }
}
