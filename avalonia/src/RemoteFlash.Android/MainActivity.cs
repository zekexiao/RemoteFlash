using Android.App;
using Android.Content;
using Android.Content.PM;
using Android.Media;
using Android.Net;
using Android.OS;
using Avalonia.Android;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.Android;

[Activity(
    Label = "remoteflash",
    MainLauncher = true,
    Theme = "@style/MyTheme.NoActionBar",
    ConfigurationChanges = ConfigChanges.Orientation | ConfigChanges.ScreenSize | ConfigChanges.UiMode |
                           ConfigChanges.Keyboard | ConfigChanges.KeyboardHidden)]
public class MainActivity : AvaloniaMainActivity
{
    private ConnectivityManager? _connectivity;
    private NetworkCallback? _networkCallback;

    protected override void OnCreate(Bundle? savedInstanceState)
    {
        base.OnCreate(savedInstanceState);
        if (MainViewModel.Current is { } vm)
            vm.CodecCaps = QueryCodecCaps();
        RegisterNetworkMonitor();
    }

    protected override void OnPause()
    {
        MainViewModel.Current?.SetBackground(true);
        base.OnPause();
    }

    protected override void OnResume()
    {
        base.OnResume();
        MainViewModel.Current?.SetBackground(false);
    }

    protected override void OnDestroy()
    {
        UnregisterNetworkMonitor();
        base.OnDestroy();
    }

    // Prefer codecs that have a hardware implementation, and tell the host
    // nothing when none is identified.
    private static int QueryCodecCaps()
    {
        var any = 0;
        var hardware = 0;
        var list = new MediaCodecList(MediaCodecListKind.RegularCodecs);
        foreach (var info in list.GetCodecInfos() ?? [])
        {
            if (info.IsEncoder)
                continue;
            foreach (var type in info.GetSupportedTypes() ?? [])
            {
                var bit = type?.ToLowerInvariant() switch
                {
                    "video/avc" => 1,
                    "video/hevc" => 2,
                    _ => 0,
                };
                if (bit == 0)
                    continue;
                any |= bit;
                // MediaCodecInfo.IsHardwareAccelerated was added in API 29;
                // the app's minimum is API 28.
                if (OperatingSystem.IsAndroidVersionAtLeast(29) && info.IsHardwareAccelerated)
                    hardware |= bit;
            }
        }
        return hardware != 0 ? hardware : any;
    }

    // Wi-Fi/cellular/VPN changes: let the session re-probe relay, direct and
    // TCP paths instead of waiting out the heartbeat timeout.
    private void RegisterNetworkMonitor()
    {
        _connectivity = GetSystemService(ConnectivityService) as ConnectivityManager;
        if (_connectivity is null)
            return;
        _networkCallback = new NetworkCallback(() => MainViewModel.Current?.NotifyNetworkChanged());
        try
        {
            _connectivity.RegisterDefaultNetworkCallback(_networkCallback);
        }
        catch (Java.Lang.Exception)
        {
            _networkCallback = null;
        }
    }

    private void UnregisterNetworkMonitor()
    {
        if (_connectivity is not null && _networkCallback is not null)
        {
            try
            {
                _connectivity.UnregisterNetworkCallback(_networkCallback);
            }
            catch (Java.Lang.Exception)
            {
            }
        }
        _connectivity = null;
        _networkCallback = null;
    }

    private sealed class NetworkCallback : ConnectivityManager.NetworkCallback
    {
        private readonly Action _onChanged;

        public NetworkCallback(Action onChanged) => _onChanged = onChanged;

        public override void OnAvailable(Network network) => _onChanged();

        public override void OnLost(Network network) => _onChanged();

        public override void OnCapabilitiesChanged(Network network, NetworkCapabilities capabilities)
        {
        }
    }
}
