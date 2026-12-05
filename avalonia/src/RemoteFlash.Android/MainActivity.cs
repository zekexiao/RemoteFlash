using Android.App;
using Android.Content;
using Android.Content.PM;
using Android.Media;
using Android.Net;
using Android.OS;
using Android.Views;
using Android.Views.InputMethods;
using Avalonia.Android;
using RemoteFlash.App.Services;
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
        // The shared view model loads control.json while the base activity
        // boots, so install the Keystore protector first.
        SecretStore.Current = new AndroidSecretStore();
        PlatformFeatures.Fullscreen = SetFullscreen;
        PlatformFeatures.ShowSoftKeyboard = ShowSoftKeyboard;
        PlatformFeatures.HideSoftKeyboard = HideSoftKeyboard;
        base.OnCreate(savedInstanceState);
        // Keep the session viewport above the soft keyboard instead of letting
        // the IME cover the bottom toolbar.
        Window?.SetSoftInputMode(SoftInput.AdjustResize);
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
    // nothing when none is identified. 4:4:4 is advertised only when the
    // decoder exposes both a High 4:4:4 profile and a 4:4:4 colour format;
    // guessing here would make the host select a stream this device cannot
    // render.
    private static int QueryCodecCaps()
    {
        var any = 0;
        var hardware = 0;
        var chroma444 = false;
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
                if (!chroma444 && Supports444(info, type!))
                    chroma444 = true;
            }
        }

        var caps = hardware != 0 ? hardware : any;
        return chroma444 ? caps | 4 : caps; // kCodecCapChroma444
    }

    private static bool Supports444(MediaCodecInfo info, string type)
    {
        try
        {
            if (info.GetCapabilitiesForType(type) is not { } caps)
                return false;
            var color = caps.ColorFormats?.Any(format =>
                (MediaCodecCapabilities)format is MediaCodecCapabilities.Formatyuv444flexible
                    or MediaCodecCapabilities.Formatyuv444interleaved) == true;
            if (!color)
                return false;
            // Android exposes the H.264 4:4:4 profile; it has no binding for
            // the HEVC Main 4:4:4 profile, so keep HEVC at 4:2:0.
            return type.Equals("video/avc", StringComparison.OrdinalIgnoreCase) &&
                   caps.ProfileLevels?.Any(level =>
                       (MediaCodecProfileType)level.Profile == MediaCodecProfileType.Avcprofilehigh444) == true;
        }
        catch (Java.Lang.Exception)
        {
            return false;
        }
    }

#pragma warning disable CA1422 // Android 15 deprecates SetDecorFitsSystemWindows; the legacy path covers API 28-29.
    private void SetFullscreen(bool enabled)
    {
        if (Window is null)
            return;
        if (enabled)
        {
            Window.AddFlags(WindowManagerFlags.Fullscreen);
            if (OperatingSystem.IsAndroidVersionAtLeast(30))
            {
                Window.SetDecorFitsSystemWindows(false);
                Window.InsetsController?.Hide(WindowInsets.Type.SystemBars());
                if (Window.InsetsController is { } controller)
                    controller.SystemBarsBehavior = (int)WindowInsetsControllerBehavior.ShowTransientBarsBySwipe;
            }
            else
            {
                Window.DecorView.SystemUiFlags =
                    SystemUiFlags.LayoutStable | SystemUiFlags.LayoutFullscreen |
                    SystemUiFlags.LayoutHideNavigation | SystemUiFlags.ImmersiveSticky |
                    SystemUiFlags.HideNavigation | SystemUiFlags.Fullscreen;
            }
        }
        else
        {
            Window.ClearFlags(WindowManagerFlags.Fullscreen);
            if (OperatingSystem.IsAndroidVersionAtLeast(30))
            {
                Window.SetDecorFitsSystemWindows(true);
                Window.InsetsController?.Show(WindowInsets.Type.SystemBars());
            }
            else
            {
                Window.DecorView.SystemUiFlags = SystemUiFlags.Visible;
            }
        }
    }
#pragma warning restore CA1422

    private void ShowSoftKeyboard()
    {
        if (GetSystemService(InputMethodService) is not InputMethodManager manager)
            return;
        var view = CurrentFocus ?? Window?.DecorView;
        if (view is not null)
            manager.ShowSoftInput(view, ShowFlags.Implicit);
    }

    private void HideSoftKeyboard()
    {
        if (GetSystemService(InputMethodService) is not InputMethodManager manager)
            return;
        var token = CurrentFocus?.WindowToken ?? Window?.DecorView?.WindowToken;
        if (token is not null)
            manager.HideSoftInputFromWindow(token, HideSoftInputFlags.None);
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
