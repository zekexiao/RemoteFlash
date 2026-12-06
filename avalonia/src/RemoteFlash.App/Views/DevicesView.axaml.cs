using Avalonia.Controls;
using Avalonia.Interactivity;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class DevicesView : UserControl
{
    public DevicesView()
    {
        InitializeComponent();
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    private void ToggleAddPanel_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is { } vm)
        {
            vm.AddPanelOpen = !vm.AddPanelOpen;
            vm.DeviceError = "";
        }
    }

    private void Connect_Click(object? sender, RoutedEventArgs e)
    {
        if (Entry(sender) is { } entry)
            Vm?.OpenConnectSheetCommand.Execute(entry);
    }

    private void Share_Click(object? sender, RoutedEventArgs e)
    {
        if (Entry(sender) is { } entry)
            Vm?.OpenShareSheetCommand.Execute(entry);
    }

    private void Delete_Click(object? sender, RoutedEventArgs e)
    {
        if (Entry(sender) is { } entry)
            Vm?.DeleteEntryCommand.Execute(entry);
    }

    private void ForgetPassword_Click(object? sender, RoutedEventArgs e)
    {
        if (Entry(sender) is { } entry)
            Vm?.ForgetEntryPasswordCommand.Execute(entry);
    }

    private static DeviceEntry? Entry(object? sender) =>
        sender is Button { DataContext: DeviceEntry entry } ? entry : null;
}
