using System.Runtime.CompilerServices;
using CommunityToolkit.Mvvm.ComponentModel;
using RemoteFlash.App.Services;

namespace RemoteFlash.App.ViewModels;

public sealed class ProxySettingsViewModel : ObservableObject
{
    private readonly ControlSettings _settings;
    private readonly Action _refreshUpdates;
    private readonly Action _refreshApp;
    private string _proxyAddress;

    internal ProxySettingsViewModel(ControlSettings settings, Action refreshUpdates, Action refreshApp)
    {
        _settings = settings;
        _refreshUpdates = refreshUpdates;
        _refreshApp = refreshApp;
        _proxyAddress = settings.ProxyAddress ?? "";
    }

    public bool ProxyEnabled => UseAppProxy || UseUpdateProxy;

    public bool UseAppProxy
    {
        get => _settings.UseAppProxy;
        set => SetToggle(UseAppProxy, value, () => _settings.UseAppProxy = value);
    }

    public bool UseUpdateProxy
    {
        get => _settings.UseUpdateProxy;
        set => SetToggle(UseUpdateProxy, value, () => _settings.UseUpdateProxy = value);
    }

    public string ProxyAddress
    {
        get => _proxyAddress;
        set
        {
            if (!SetProperty(ref _proxyAddress, value?.Trim() ?? ""))
                return;
            OnPropertyChanged(nameof(InvalidProxyAddress));
            var valid = !InvalidProxyAddress;
            Apply(() =>
            {
                _settings.DraftProxyAddress = valid ? null : _proxyAddress;
                if (valid)
                    _settings.ProxyAddress = _proxyAddress;
            }, save: valid);
        }
    }

    public bool InvalidProxyAddress => !HttpProxyOptions.TryParseAddress(ProxyAddress, out _);

    private void SetToggle(bool current, bool value, Action change, [CallerMemberName] string? name = null)
    {
        if (current == value)
            return;
        Apply(change);
        OnPropertyChanged(name);
        OnPropertyChanged(nameof(ProxyEnabled));
    }

    private void Apply(Action change, bool save = true)
    {
        var app = _settings.AppProxy;
        var update = _settings.UpdateProxy;
        change();
        if (save)
            _settings.Save();
        if (update != _settings.UpdateProxy)
            _refreshUpdates();
        if (app != _settings.AppProxy)
            _refreshApp();
    }
}
