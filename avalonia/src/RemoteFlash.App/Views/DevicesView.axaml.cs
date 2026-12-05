using Avalonia.Controls;
using Avalonia.Interactivity;
using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class DevicesView : UserControl
{
    public DevicesView()
    {
        InitializeComponent();
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    private void ConnectDevice_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is Button { DataContext: ManagedDevice device })
            Vm?.ConnectDeviceCommand.Execute(device);
    }

    private void DeleteDevice_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is Button { DataContext: ManagedDevice device })
            Vm?.DeleteDeviceCommand.Execute(device);
    }
}
