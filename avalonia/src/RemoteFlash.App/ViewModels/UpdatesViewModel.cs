using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text.Json;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using RemoteFlash.App.Services;

namespace RemoteFlash.App.ViewModels;

public sealed partial class UpdatesViewModel : ObservableObject, IDisposable
{
    private readonly ControlSettings _settings;
    private readonly string _currentVersion;
    private readonly DispatcherTimer _timer = new() { Interval = TimeSpan.FromHours(6) };
    private readonly bool _windowsX64 = OperatingSystem.IsWindows() && RuntimeInformation.ProcessArchitecture == Architecture.X64;
    private CancellationTokenSource? _check;
    private AvailableRelease? _release;
    private bool _started;

    [ObservableProperty] private bool _busy;
    [ObservableProperty] private string _status = "";

    public bool AutomaticChecks
    {
        get => _settings.AutomaticUpdateChecks;
        set
        {
            if (_settings.AutomaticUpdateChecks == value)
                return;
            _settings.AutomaticUpdateChecks = value;
            _settings.Save();
            OnPropertyChanged();
            if (_started)
                ConfigureChecks();
        }
    }

    public bool HasUpdate => _release is not null;
    public string Notice => _release is { } update ? Strings.Format(Strings.UpdateAvailable, update.Version) : "";
    public string ActionText => _release?.Installer is not null ? Strings.DownloadAndInstall : Strings.ViewReleasePage;

    internal UpdatesViewModel(ControlSettings settings, string currentVersion)
    {
        _settings = settings;
        _currentVersion = currentVersion;
        _timer.Tick += (_, _) => _ = CheckAsync();
    }

    internal void Start()
    {
        _started = true;
        ConfigureChecks();
    }

    private void ConfigureChecks()
    {
        if (AutomaticChecks)
        {
            _ = CheckAsync();
            _timer.Start();
        }
        else
        {
            StopChecks();
            SetRelease(null);
        }
    }

    private void StopChecks()
    {
        _timer.Stop();
        var check = _check;
        _check = null;
        check?.Cancel();
    }

    internal void RefreshProxyRoute()
    {
        if (!_started || !AutomaticChecks)
            return;
        StopChecks();
        ConfigureChecks();
    }

    private async Task CheckAsync()
    {
        if (_check is not null || !AutomaticChecks)
            return;

        using var check = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        _check = check;
        try
        {
            var release = await ReleaseUpdates.CheckAsync(_currentVersion, _windowsX64, _settings.UpdateProxy, check.Token);
            if (!check.IsCancellationRequested)
                SetRelease(release);
        }
        catch (Exception ex) when (ex is HttpRequestException or IOException or OperationCanceledException or
                                         JsonException or InvalidOperationException or KeyNotFoundException)
        {
        }
        finally
        {
            if (ReferenceEquals(_check, check))
                _check = null;
        }
    }

    private void SetRelease(AvailableRelease? release)
    {
        if (!SetProperty(ref _release, release, nameof(HasUpdate)))
            return;
        Status = "";
        OnPropertyChanged(nameof(Notice));
        OnPropertyChanged(nameof(ActionText));
    }

    internal async Task ApplyAsync(Func<Uri, Task<bool>> openPage, Action installerStarted)
    {
        if (Busy || _release is not { } release)
            return;

        Busy = true;
        try
        {
            if (release.Installer is not null)
            {
                Status = Strings.DownloadingAndStartingTheInstaller;
                await ReleaseUpdates.LaunchInstallerAsync(release, _settings.UpdateProxy);
                Status = "";
                installerStarted();
            }
            else
            {
                Status = await openPage(release.Page) ? "" : Strings.CouldNotOpenTheReleasePage;
            }
        }
        catch (Exception ex) when (ex is HttpRequestException or IOException or InvalidDataException or
                                         UnauthorizedAccessException or OperationCanceledException or
                                         InvalidOperationException or Win32Exception)
        {
            Status = Strings.UpdateFailed;
        }
        finally
        {
            Busy = false;
        }
    }

    public void Dispose() => StopChecks();
}
