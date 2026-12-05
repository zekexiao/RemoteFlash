using Avalonia.Controls;
using Avalonia.Interactivity;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class ControlCenterView : UserControl
{
    public ControlCenterView()
    {
        InitializeComponent();
    }

    private MainViewModel? ViewModel => DataContext as MainViewModel;

    private void NavHome_Click(object? sender, RoutedEventArgs e) => Select(0);

    private void NavDevices_Click(object? sender, RoutedEventArgs e) => Select(1);

    private void NavSettings_Click(object? sender, RoutedEventArgs e) => Select(2);

    private void NavAccount_Click(object? sender, RoutedEventArgs e) => Select(3);

    private void Select(int index)
    {
        if (ViewModel is { } viewModel)
        {
            viewModel.SelectedTabIndex = index;
        }
    }
}
