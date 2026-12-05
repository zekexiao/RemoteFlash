namespace RemoteFlash.App.Services;

// Small platform seams the shared UI needs. The Android head installs the
// immersive-mode handler; the desktop head lets Avalonia manage WindowState.
public static class PlatformFeatures
{
    public static Action<bool>? Fullscreen { get; set; }
    public static Action? ShowSoftKeyboard { get; set; }
    public static Action? HideSoftKeyboard { get; set; }

    public static bool IsAndroid => OperatingSystem.IsAndroid();

    public static void SetFullscreen(bool enabled) => Fullscreen?.Invoke(enabled);
}
