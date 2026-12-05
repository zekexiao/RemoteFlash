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
}
