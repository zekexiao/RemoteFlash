using RemoteFlash.App.Services;

namespace RemoteFlash.App.ViewModels;

// How the user picked this device on the detail sheet. Watch and Files both
// establish a normal session first; they only change what the client does
// with it (suppress input, or open the file picker once connected).
public enum DeviceConnectMode
{
    Control,
    Watch,
    Files,
}

// One row of the unified device list. Account devices, saved devices and
// recent connections are three storage shapes for the same user intent
// ("connect to a computer I know"), so the list shows them side by side and
// keeps the underlying record for the row actions.
public sealed class DeviceEntry
{
    // Password-cache key: the 9-digit device ID, or "host:port" for a direct
    // connection. Matches ConnectionProfile keys used by the secret store.
    public string Key { get; init; } = "";
    public string Title { get; init; } = "";
    public string Subtitle { get; init; } = "";
    public string Source { get; init; } = "";
    public string LastSeenText { get; init; } = "";
    public bool HasSavedPassword { get; init; }
    public string DeviceId { get; init; } = "";
    public string Host { get; init; } = "";
    public string PortText { get; init; } = "47800";

    public ManagedDevice? Saved { get; init; }
    public AccountDevice? Account { get; init; }
    public RecentConnection? Recent { get; init; }

    public bool IsAccount => Account is not null;
    public bool CanShare => Account is not null;

    // Reachability is explicit: account and saved-by-ID rows are device-ID
    // targets, everything else is a direct address.
    public ConnectionTargetKind TargetKind =>
        DeviceId.Length > 0 ? ConnectionTargetKind.DeviceId : ConnectionTargetKind.Direct;
    public bool IsDeviceId => TargetKind == ConnectionTargetKind.DeviceId;
    public string TargetLabel => IsDeviceId ? Strings.DeviceID : Strings.DirectIP;

    // Saved devices and recent-only connections can both be taken off the list;
    // account devices are owned by the account, not by this client.
    public bool CanDelete => Saved is not null || Recent is not null;
    public bool ShowLastSeen => LastSeenText.Length > 0;
    public bool HasActions => CanShare || CanDelete || HasSavedPassword;

    // Phones keep the primary action on the row and move the rest below it;
    // desktop has the width to keep everything on one line.
    public bool Compact => OperatingSystem.IsAndroid();
}
