using Avalonia.Controls;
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
