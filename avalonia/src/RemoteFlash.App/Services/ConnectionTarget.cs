namespace RemoteFlash.App.Services;

// How a connection reaches the host. The choice is explicit: a device ID is
// resolved through the relay, while an address is dialled directly. Keeping it
// a value type stops "is this string 9 digits?" from being re-implemented in
// the view model, the device list and the password cache.
public enum ConnectionTargetKind
{
    Direct,
    DeviceId,
}

public sealed record ConnectionTarget(ConnectionTargetKind Kind, string DeviceId, string Host, int Port)
{
    public static ConnectionTarget ForDeviceId(string deviceId) =>
        new(ConnectionTargetKind.DeviceId, deviceId, "", 0);

    public static ConnectionTarget ForAddress(string host, int port) =>
        new(ConnectionTargetKind.Direct, "", host, port);

    public string Key => Kind == ConnectionTargetKind.DeviceId ? DeviceId : $"{Host}:{Port}";

    public bool IsDeviceId => Kind == ConnectionTargetKind.DeviceId;

    public static bool ValidDeviceId(string value) =>
        value.Length == 9 && value.All(char.IsAsciiDigit);
}
