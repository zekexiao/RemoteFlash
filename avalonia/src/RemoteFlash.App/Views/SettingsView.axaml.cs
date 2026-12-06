using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class SettingsView : UserControl
{
    public SettingsView()
    {
        InitializeComponent();
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    private void AppearanceSystem_Click(object? sender, RoutedEventArgs e) => SetAppearance(0);

    private void AppearanceLight_Click(object? sender, RoutedEventArgs e) => SetAppearance(1);

    private void AppearanceDark_Click(object? sender, RoutedEventArgs e) => SetAppearance(2);

    private void SetAppearance(int value)
    {
        if (Vm is { } vm)
            vm.SelectedAppearance = value;
    }

    private async void CopyMasterRegistration_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var link = vm.GetMasterRegistrationLink();
        if (link.Length == 0)
        {
            vm.MasterRegistrationStatus = "请先填写有效的中继地址";
            return;
        }
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        await clipboard.SetTextAsync(link);
        vm.MasterRegistrationStatus = "注册串已复制到本机剪贴板";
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
}
