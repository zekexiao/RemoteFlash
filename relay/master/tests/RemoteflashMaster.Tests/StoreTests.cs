using System.Text;
using System.Text.Json;
using Microsoft.Data.Sqlite;
using Xunit;

namespace Remoteflash.Master.Tests;

public sealed class StoreTests : IDisposable
{
    private readonly List<string> _directories = [];

    private string TempDirectory()
    {
        string dir = Path.Combine(Path.GetTempPath(), "rf-dotnet-test-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        _directories.Add(dir);
        return dir;
    }

    public void Dispose()
    {
        foreach (string dir in _directories)
        {
            try
            {
                Directory.Delete(dir, true);
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }
    }

    private static byte[] Binding(string id)
    {
        byte[] key = new byte[Wire.IdentityKeySize];
        for (int i = 0; i < key.Length; i++)
        {
            key[i] = (byte)(i ^ id[0]);
        }
        return key;
    }

    [Fact]
    public void BindingsSurviveRestart()
    {
        string path = Path.Combine(TempDirectory(), "relay.db");
        byte[] key = Binding("123456789");
        using (Store store = Store.Open(path)!)
        {
            store.SaveBinding("123456789", key);
            store.SaveBinding("223456789", key);
            store.DeleteBinding("223456789");
        }

        using Store reopened = Store.Open(path)!;
        Dictionary<string, byte[]> bindings = reopened.LoadBindings();
        Assert.Single(bindings);
        Assert.Equal(key, bindings["123456789"]);
    }

    [Fact]
    public void AuditSurvivesRestart()
    {
        string path = Path.Combine(TempDirectory(), "relay.db");
        using (Store store = Store.Open(path)!)
        {
            store.AddAudit(new AuditEvent
            {
                Time = 10, Kind = "signup", Actor = "a@example.com", Detail = "account created",
            });
            store.AddAudit(new AuditEvent
            {
                Time = 11, Kind = "admin", Actor = "admin", Detail = "plan x=pro", Remote = "127.0.0.1",
            });
        }

        using Store reopened = Store.Open(path)!;
        List<AuditEvent> events = reopened.RecentAudit(0);
        Assert.Equal(2, events.Count);
        Assert.Equal("admin", events[0].Kind);
        Assert.Equal("signup", events[1].Kind);
    }

    [Fact]
    public void ImportsLegacyStateFile()
    {
        string dir = TempDirectory();
        string path = Path.Combine(dir, "master.state");
        byte[] key = Binding("123456789");
        File.WriteAllText(path, "123456789 " + Convert.ToHexString(key) + "\n", new UTF8Encoding(false));

        using Store store = Store.Open(path)!;
        Dictionary<string, byte[]> bindings = store.LoadBindings();
        Assert.Single(bindings);
        Assert.Equal(key, bindings["123456789"]);
        Assert.True(File.Exists(path + ".pre-sqlite"));

        using var connection = new SqliteConnection($"Data Source={path}");
        connection.Open();
        using SqliteCommand command = connection.CreateCommand();
        command.CommandText = "PRAGMA user_version";
        Assert.Equal(Store.SchemaVersion, Convert.ToInt32(command.ExecuteScalar()));
    }

    [Fact]
    public void ImportsExplicitLegacyStateFile()
    {
        string dir = TempDirectory();
        string legacyPath = Path.Combine(dir, "master.state");
        byte[] key = Binding("323456789");
        File.WriteAllText(legacyPath, "323456789 " + Convert.ToHexString(key) + "\n", new UTF8Encoding(false));

        using Store store = Store.Open(Path.Combine(dir, "relay.db"))!;
        store.ImportLegacyStateFile(legacyPath);
        Dictionary<string, byte[]> bindings = store.LoadBindings();
        Assert.Single(bindings);
        Assert.Equal(key, bindings["323456789"]);
        Assert.False(File.Exists(legacyPath));
    }

    [Fact]
    public void AccountTablesSurviveRestart()
    {
        string path = Path.Combine(TempDirectory(), "relay.db");
        const string userId = "user-id";
        const string deviceId = "123456789";
        AccountData data = AccountData.Create();
        data.Users[userId] = new AccountUser
        {
            Id = userId, Email = "user@example.com", PasswordSalt = [1], PasswordHash = [2],
            PasswordIterations = 1000, TenantId = [3], Plan = "pro", CreatedAt = 4, Status = "disabled",
        };
        data.Sessions["token-hash"] = new AccountSession { UserId = userId, CreatedAt = 5, ExpiresAt = 6 };
        data.Devices[deviceId] = new AccountDevice
        {
            DeviceId = deviceId, HostKey = Binding(deviceId), UserId = userId, Name = "device",
            RefreshHash = "refresh-hash", CreatedAt = 7, LastSeen = 8,
        };
        data.Enrollments["code-hash"] = new AccountEnrollment
        {
            UserId = userId, Name = "enrollment", CreatedAt = 9, ExpiresAt = 10, Used = true,
        };
        data.Shares[AccountService.ShareKey(deviceId, userId)] = "control";
        data.RevokedDevices[deviceId] = 11;
        data.RevokedTenants["tenant-id"] = 12;
        data.RevokedUsers[userId] = 13;

        using (Store store = Store.Open(path)!)
        {
            Assert.False(store.LoadAccount().Found);
            store.SaveAccount(data);
        }

        using Store reopened = Store.Open(path)!;
        var (actual, found) = reopened.LoadAccount();
        Assert.True(found);
        Assert.Equal(JsonSerializer.Serialize(data), JsonSerializer.Serialize(actual));

        reopened.SaveAccount(AccountData.Create());
        Assert.False(reopened.LoadAccount().Found);
    }

    [Fact]
    public void AccountImportsLegacyJson()
    {
        string dir = TempDirectory();
        using Store store = Store.Open(Path.Combine(dir, "relay.db"))!;

        byte[] salt = Encoding.ASCII.GetBytes("0123456789abcdef");
        string userId = new string('a', 32);
        AccountData legacy = AccountData.Create();
        legacy.Users[userId] = new AccountUser
        {
            Id = userId,
            Email = "legacy@example.com",
            PasswordSalt = salt,
            PasswordHash = AccountService.Pbkdf2Sha256(Encoding.UTF8.GetBytes("password123"), salt, 1000),
            PasswordIterations = 1000,
            TenantId = new byte[16],
            Plan = "free",
            CreatedAt = 1,
            Status = "active",
        };
        string jsonPath = Path.Combine(dir, AccountService.DataFilename);
        File.WriteAllText(jsonPath, JsonSerializer.Serialize(legacy), new UTF8Encoding(false));

        var service = new AccountService(dir, 3600, store);
        service.Login("legacy@example.com", "password123");
        Assert.True(File.Exists(jsonPath + ".imported"));

        var reopened = new AccountService(dir, 3600, store);
        Assert.Single(reopened.AdminSnapshot().Users);
    }
}
