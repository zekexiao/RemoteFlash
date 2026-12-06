using System.Text.Json;
using System.Text.Json.Serialization;
using RemoteFlash.Native;

namespace RemoteFlash.App.Services;

public sealed class ManagedDevice
{
    // A saved device is either reached by 9-digit device ID (cross-network, via
    // the relay) or by a LAN address (Host+Port, no master involved). Exactly
    // one of the two shapes is filled in.
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public string Group { get; set; } = "";
    public string Host { get; set; } = "";
    public int Port { get; set; } = 47800;

    // Matches the password-cache key and RecentConnection.Target: the device ID,
    // or "host:port" for a direct connection.
    [JsonIgnore]
    public string Key => Id.Length > 0 ? Id : $"{Host}:{Port}";
}

public sealed class RecentConnection
{
    public string Target { get; set; } = "";
    public string Host { get; set; } = "";
    public int Port { get; set; } = 47800;
    public string DeviceId { get; set; } = "";
    public DateTime LastSeen { get; set; } = DateTime.Now;
}

// Control-center state persisted next to known_hosts. Passwords are never
// written here: the access password is entered per connection, and the
// permanent host password belongs to the host/service credential store.
public sealed class ControlSettings
{
    public int HostPort { get; set; } = 47800;
    public int Fps { get; set; } = 144;
    public int BitrateMbps { get; set; } = 30;
    public string Codec { get; set; } = "hevc";
    public string Chroma { get; set; } = "420";
    public int Monitor { get; set; }
    public bool Adaptive { get; set; } = true;
    // Discovery/relay address of the master ("host[:port]", relay port defaults
    // to 47810). Device-ID connections and the account control plane both live
    // on that host, so the control center stores this one address and derives
    // the account URL from it (AccountServer in MainViewModel).
    public string MasterAddress { get; set; } = "";
    public bool ForceRelay { get; set; }
    public int TempPasswordMode { get; set; }

    public string ConnectHost { get; set; } = "127.0.0.1";
    public string ConnectPort { get; set; } = "47800";
    public string ConnectDeviceId { get; set; } = "";
    public bool ConnectForceRelay { get; set; }
    public int DefaultQuality { get; set; } = 1;
    public bool RememberPasswords { get; set; } = true;

    // 0 follows the system appearance, 1 pins light, 2 pins dark.
    public int Appearance { get; set; }

    // Optional account control plane. The token and cached session ticket are
    // stored as keystore blobs, never as plaintext.
    public bool AccountEnabled { get; set; }
    public string AccountEmail { get; set; } = "";
    public string AccountPlan { get; set; } = "";
    public string AccountTokenBlob { get; set; } = "";
    public string AccountTicketBlob { get; set; } = "";
    public string AccountTicketDevice { get; set; } = "";
    public long AccountTicketExpiresAt { get; set; }

    // Host-side device enrollment (account.cert/account.id). The refresh token
    // is a device credential and is stored encrypted like the account token.
    public string AccountDeviceId { get; set; } = "";
    public string AccountDeviceRefreshBlob { get; set; } = "";
    public long AccountDeviceCertExpiresAt { get; set; }
    public string AccountHostName { get; set; } = "";

    // Encrypted access passwords keyed by connection target ("123456789" for
    // a device ID, "host:port" for an address). Empty entries are removed.
    public Dictionary<string, string> PasswordBlobs { get; set; } = [];

    // The relay access key is a deployment secret; keep it encrypted too.
    public string MasterKeyBlob { get; set; } = "";

    public List<ManagedDevice> Devices { get; set; } = [];
    public List<RecentConnection> Recents { get; set; } = [];

    [JsonIgnore]
    public static string FilePath => Path.Combine(SessionController.StateDirectory, "control.json");

    public static ControlSettings Load()
    {
        try
        {
            if (File.Exists(FilePath))
            {
                var text = File.ReadAllText(FilePath);
                var loaded = JsonSerializer.Deserialize(text, ControlSettingsJsonContext.Default.ControlSettings);
                if (loaded is not null)
                {
                    loaded.PasswordBlobs ??= [];
                    loaded.Devices ??= [];
                    loaded.Recents ??= [];
                    MigrateRelaySettings(loaded, text);
                    return loaded;
                }
            }
        }
        catch (IOException)
        {
        }
        catch (JsonException)
        {
        }
        return new ControlSettings();
    }

    // Older builds stored separate host/client relay addresses and an account
    // URL. Fold them into MasterAddress/MasterKeyBlob once; the legacy
    // properties are gone from the class, so they disappear on the next save.
    private static void MigrateRelaySettings(ControlSettings settings, string json)
    {
        if (string.IsNullOrWhiteSpace(settings.MasterAddress))
        {
            settings.MasterAddress = NormalizeMasterAddress(FirstNonEmpty(
                LegacyString(json, "ConnectRelay"),
                LegacyString(json, "Relay")));
            if (settings.MasterAddress.Length == 0)
                settings.MasterAddress = HostFromAccountUrl(LegacyString(json, "AccountServer"));
        }

        if (string.IsNullOrEmpty(settings.MasterKeyBlob))
        {
            foreach (var name in new[] { "ConnectRelayKeyBlob", "RelayKeyBlob" })
            {
                var legacy = LegacyString(json, name);
                if (legacy.Length > 0)
                {
                    settings.MasterKeyBlob = legacy;
                    break;
                }
            }
        }
    }

    private static string LegacyString(string json, string name)
    {
        try
        {
            using var document = JsonDocument.Parse(json);
            return document.RootElement.ValueKind == JsonValueKind.Object &&
                   document.RootElement.TryGetProperty(name, out var value) &&
                   value.ValueKind == JsonValueKind.String
                ? value.GetString() ?? ""
                : "";
        }
        catch (JsonException)
        {
            return "";
        }
    }

    private static string FirstNonEmpty(params string[] values) =>
        values.FirstOrDefault(value => !string.IsNullOrWhiteSpace(value))?.Trim() ?? "";

    // "https://relay.example.com" and "relay.example.com:47810" both mean the
    // master at relay.example.com; the port is the relay port (47810 by
    // default). The account URL is derived from the host, not stored.
    public static string NormalizeMasterAddress(string value)
    {
        var text = value.Trim();
        if (text.Length == 0)
            return "";
        if (Uri.TryCreate(text, UriKind.Absolute, out var uri) &&
            (uri.Scheme == Uri.UriSchemeHttp || uri.Scheme == Uri.UriSchemeHttps) &&
            uri.Host.Length > 0)
        {
            var host = uri.Host.Contains(':') ? $"[{uri.Host}]" : uri.Host;
            return uri.IsDefaultPort ? host : $"{host}:{uri.Port}";
        }
        return text;
    }

    // Legacy AccountServer was the admin URL (usually behind an HTTPS reverse
    // proxy); its port belongs to the account listener, not the relay.
    public static string HostFromAccountUrl(string value)
    {
        var text = value.Trim();
        if (text.Length == 0)
            return "";
        if (Uri.TryCreate(text, UriKind.Absolute, out var uri) &&
            (uri.Scheme == Uri.UriSchemeHttp || uri.Scheme == Uri.UriSchemeHttps) &&
            uri.Host.Length > 0)
            return uri.Host.Contains(':') ? $"[{uri.Host}]" : uri.Host;
        return text;
    }

    public void Save()
    {
        try
        {
            var path = FilePath;
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var temp = path + ".tmp";
            File.WriteAllText(temp, JsonSerializer.Serialize(this, ControlSettingsJsonContext.Default.ControlSettings));
            File.Move(temp, path, overwrite: true);
        }
        catch (IOException)
        {
        }
        catch (UnauthorizedAccessException)
        {
        }
    }

    public void AddRecent(RecentConnection recent)
    {
        var existing = Recents.FirstOrDefault(r => string.Equals(r.Target, recent.Target, StringComparison.Ordinal));
        if (existing is not null)
            Recents.Remove(existing);
        Recents.Insert(0, recent);
        while (Recents.Count > 20)
            Recents.RemoveAt(Recents.Count - 1);
        Save();
    }
}

// Source-generated so control.json keeps working after trimming/NativeAOT,
// where the reflection-based serializer is unavailable.
[JsonSourceGenerationOptions(
    WriteIndented = true,
    PropertyNameCaseInsensitive = true,
    DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull)]
[JsonSerializable(typeof(ControlSettings))]
internal sealed partial class ControlSettingsJsonContext : JsonSerializerContext;
