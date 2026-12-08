namespace RemoteFlash.Native;

// First-contact direct connection: the user must compare this fingerprint with
// the one shown on the host before any encrypted traffic starts.
public sealed record HostKeyPrompt(string Target, string Fingerprint);

public enum ServerMode
{
    Legacy = 0,
    DirectIp = 1,
    Forward = 2,
    Enterprise = 3,
}

public sealed class ConnectionProfile
{
    public string Host { get; init; } = "";
    public int Port { get; init; } = 47800;
    // Device-id mode: the master resolves this id. Host is then unused.
    public string DeviceId { get; init; } = "";
    public string Password { get; init; } = "";
    public string Relay { get; init; } = "";
    public string RelayKey { get; init; } = "";
    public ServerMode ServerMode { get; init; }
    public string DeploymentId { get; init; } = "";
    public bool ForceRelay { get; init; }
    public bool RelayTcpOnly { get; init; }
    public Uri? RelayProxy { get; init; }
    public Func<string, Uri?>? ResolveRelayProxy { get; init; }
    // kCodecCap bitmask advertised to the host (0 = platform default).
    public int CodecCaps { get; init; }
    public byte[]? AccountTicket { get; init; }
}
