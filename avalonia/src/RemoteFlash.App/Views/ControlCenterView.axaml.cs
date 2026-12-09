using Avalonia.Controls;
using Avalonia.Interactivity;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class ControlCenterView : UserControl
{
    public ControlCenterView()
    {
        InitializeComponent();
        // ExperimentalAcrylicBorder throws when its material resource goes null
        // while Android recreates the activity; the sidebar is desktop-only.
        if (OperatingSystem.IsAndroid() && SidebarAcrylic.Parent is Panel panel)
            panel.Children.Remove(SidebarAcrylic);
    }

    private MainViewModel? ViewModel => DataContext as MainViewModel;

    private void NavDevices_Click(object? sender, RoutedEventArgs e) => Select(0);

    private void NavShare_Click(object? sender, RoutedEventArgs e) => Select(1);

    private void NavSettings_Click(object? sender, RoutedEventArgs e) => Select(2);

    private async void Update_Click(object? sender, RoutedEventArgs e)
    {
        if (ViewModel is { } viewModel && TopLevel.GetTopLevel(this) is { } topLevel)
            await viewModel.Updates.ApplyAsync(topLevel.Launcher.LaunchUriAsync, () =>
            {
                if (topLevel is MainWindow window)
                    window.RequestExit();
            });
    }

    private void Select(int index)
    {
        if (ViewModel is { } viewModel)
        {
            viewModel.SelectedTabIndex = index;
            // The detail sheet belongs to the device page; leaving it would
            // otherwise leave the panel open when the user comes back.
            if (index != 0)
                viewModel.DeviceList.CloseDeviceDetail();
        }
    }
}
