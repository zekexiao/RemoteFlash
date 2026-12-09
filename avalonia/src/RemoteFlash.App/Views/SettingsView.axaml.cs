using System.ComponentModel;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class SettingsView : UserControl
{
    public SettingsView()
    {
        InitializeComponent();
    }

    private SettingsViewModel? Vm => DataContext as SettingsViewModel;

    private async void BrowserSignIn_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is { } vm && TopLevel.GetTopLevel(this)?.Launcher is { } launcher)
            await vm.LoginBrowserAsync(launcher.LaunchUriAsync);
    }

    private async void OpenDiagnosticLog_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm || TopLevel.GetTopLevel(this)?.Launcher is not { } launcher)
            return;

        DiagnosticLogStatus.Text = null;
        try
        {
            var file = vm.Main.Sharing.Hosting.FindDiagnosticLog();
            if (file is null || !file.Exists)
                DiagnosticLogStatus.Text = Strings.DiagnosticLogNotFound;
            else if (!await launcher.LaunchFileInfoAsync(file))
                DiagnosticLogStatus.Text = Strings.CouldNotOpenDiagnosticLog;
        }
        catch (UnauthorizedAccessException)
        {
            DiagnosticLogStatus.Text = Strings.DiagnosticLogAccessDenied;
        }
        catch (Exception error) when (error is IOException or Win32Exception)
        {
            DiagnosticLogStatus.Text = Strings.CouldNotOpenDiagnosticLog;
        }
    }

    private async void CopyRelayLink_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var link = vm.GetRelayLink();
        if (link.Length == 0)
        {
            vm.RelayLinkStatus = Strings.EnterAValidRelayAddressFirst;
            return;
        }
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        await clipboard.SetTextAsync(link);
        vm.RelayLinkStatus = Strings.RelayStringCopied;
    }

    private async void PasteRelayLink_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        var text = await clipboard.TryGetTextAsync();
        if (string.IsNullOrWhiteSpace(text))
        {
            vm.RelayLinkStatus = Strings.NoTextOnTheLocalClipboard;
            return;
        }
        vm.RelayLinkInput = text;
        vm.ApplyRelayLink(text);
    }
}
