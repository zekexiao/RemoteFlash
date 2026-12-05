using System.Text.Json;
using System.Text.Json.Serialization;
using RemoteFlash.Native;

namespace RemoteFlash.App.Services;

public sealed class ManagedDevice
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public string Group { get; set; } = "";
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
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNameCaseInsensitive = true,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
    };

    public int HostPort { get; set; } = 47800;
    public int Fps { get; set; } = 144;
    public int BitrateMbps { get; set; } = 30;
    public string Codec { get; set; } = "hevc";
    public string Chroma { get; set; } = "420";
    public int Monitor { get; set; }
    public bool Adaptive { get; set; } = true;
    public string Relay { get; set; } = "";
    public bool ForceRelay { get; set; }
    public int TempPasswordMode { get; set; }

    public string ConnectHost { get; set; } = "127.0.0.1";
    public string ConnectPort { get; set; } = "47800";
    public string ConnectDeviceId { get; set; } = "";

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
                var loaded = JsonSerializer.Deserialize<ControlSettings>(File.ReadAllText(FilePath), JsonOptions);
                if (loaded is not null)
                    return loaded;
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

    public void Save()
    {
        try
        {
            var path = FilePath;
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var temp = path + ".tmp";
            File.WriteAllText(temp, JsonSerializer.Serialize(this, JsonOptions));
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
