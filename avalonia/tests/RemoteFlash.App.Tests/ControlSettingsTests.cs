using System.Text.Json;
using RemoteFlash.App.Services;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class ControlSettingsTests
{
    [Fact]
    public void LegacyFileLoadsAndSavesInTheSameFormat()
    {
        var directory = Directory.CreateTempSubdirectory();
        try
        {
            var path = Path.Combine(directory.FullName, "control.json");
            File.WriteAllText(path, """
                {
                  "fps": 60,
                  "Language": 1,
                  "UseUpdateProxy": false,
                  "CONNECTPORT": "47801",
                  "Devices": [{"id": "123456789", "name": "Office"}],
                  "PasswordBlobs": null,
                  "Recents": null,
                  "Codec": null,
                  "SomeOldSetting": 42
                }
                """);

            var settings = ControlSettings.Load(path);
            Assert.Equal(60, settings.Fps);
            Assert.Equal(AppLanguage.SimplifiedChinese, settings.Language);
            Assert.False(settings.UseUpdateProxy);
            Assert.True(settings.AutomaticUpdateChecks);
            Assert.Equal("47801", settings.ConnectPort);
            Assert.Equal("Office", Assert.Single(settings.Devices).Name);
            Assert.Empty(settings.PasswordBlobs);
            Assert.Empty(settings.Recents);
            Assert.Empty(settings.HostSessionOptions);
            Assert.Null(settings.Codec);

            settings.Save(path);
            using var saved = JsonDocument.Parse(File.ReadAllText(path));
            Assert.Equal(60, saved.RootElement.GetProperty("Fps").GetInt32());
            Assert.Equal(1, saved.RootElement.GetProperty("Language").GetInt32());
            Assert.False(saved.RootElement.TryGetProperty("Codec", out _));
            Assert.False(saved.RootElement.TryGetProperty("SomeOldSetting", out _));
            Assert.False(saved.RootElement.GetProperty("Devices")[0].TryGetProperty("Key", out _));
            Assert.False(File.Exists(path + ".tmp"));

            var loaded = ControlSettings.Load(path);
            Assert.Equal("hevc", loaded.Codec);
            Assert.Equal(settings.ConnectPort, loaded.ConnectPort);
            Assert.Equal(settings.Devices[0].Key, Assert.Single(loaded.Devices).Key);

            File.WriteAllText(path, """{"Fps":"wrong type"}""");
            Assert.Equal(144, ControlSettings.Load(path).Fps);
        }
        finally
        {
            directory.Delete(recursive: true);
        }
    }

    [Fact]
    public void SessionOptionsRememberEachTargetWithoutChangingDefaults()
    {
        var directory = Directory.CreateTempSubdirectory();
        try
        {
            var path = Path.Combine(directory.FullName, "control.json");
            File.WriteAllText(path, """
                {
                  "DefaultQuality": 5,
                  "CustomBitrateMbps": 20,
                  "CustomFps": 120,
                  "CustomCodec": 1,
                  "CustomChroma": 0,
                  "ShowSessionHud": false
                }
                """);
            var settings = ControlSettings.Load(path);
            var device = ConnectionTarget.ForDeviceId("123456789");
            var address = ConnectionTarget.ForAddress("Host.test", 47800);
            var otherPort = ConnectionTarget.ForAddress("host.test", 47801);
            var originalDefaults = new SessionOptions(5, 20, 120, 1, 0, false);
            Assert.Equal(originalDefaults, settings.GetSessionOptions(device));
            Assert.Equal(originalDefaults, settings.GetSessionOptions(address));

            Assert.True(settings.RememberSessionOptions(device, originalDefaults));
            var edited = new SessionOptions(4, 12, 60, 0, 2, true);
            Assert.True(settings.RememberSessionOptions(address, edited));
            Assert.False(settings.RememberSessionOptions(address, edited));
            Assert.Equal(originalDefaults, settings.GetSessionOptions(otherPort));
            settings.DefaultQuality = 1;
            settings.ShowSessionHud = true;
            settings.Save(path);

            var loaded = ControlSettings.Load(path);
            Assert.Equal(originalDefaults, loaded.GetSessionOptions(device));
            Assert.Equal(edited, loaded.GetSessionOptions(ConnectionTarget.ForAddress("host.test", 47800)));
            Assert.Equal(originalDefaults with { Quality = 1, ShowHud = true }, loaded.GetSessionOptions(otherPort));
        }
        finally
        {
            directory.Delete(recursive: true);
        }
    }
}
