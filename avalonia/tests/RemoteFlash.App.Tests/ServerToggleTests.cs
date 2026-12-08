using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;
using RemoteFlash.Native;
using Xunit;

namespace RemoteFlash.App.Tests;

[CollectionDefinition(nameof(ServerToggleTests), DisableParallelization = true)]
[Collection(nameof(ServerToggleTests))]
public sealed class ServerToggleTests
{
    [Theory]
    [InlineData(ServerMode.Enterprise)]
    [InlineData(ServerMode.Legacy)]
    [InlineData(ServerMode.Forward)]
    public void ServerToggleRestoresTheSavedProfileAndCredentialsAfterRestart(ServerMode mode)
    {
        const string variable = "REMOTEFLASH_STATE_DIR";
        var previousDirectory = Environment.GetEnvironmentVariable(variable);
        var previousStore = SecretStore.Current;
        var directory = Directory.CreateTempSubdirectory();
        try
        {
            Environment.SetEnvironmentVariable(variable, directory.FullName);
            SecretStore.Current = new TestSecretStore();
            const string address = "127.0.0.1:47810";
            var profile = new ServerProfile(mode, address,
                mode == ServerMode.Enterprise ? "https://127.0.0.1:1" : "");
            var settings = new ControlSettings
            {
                ServerProfile = mode == ServerMode.Legacy ? null : profile,
                RelayAddress = mode == ServerMode.Legacy ? address : "",
                RelayKeyBlob = mode == ServerMode.Legacy ? "test:access-key" : "",
                AccountTokenBlob = mode == ServerMode.Forward ? "" : "test:account-token",
                AccountServerAddress = profile.AccountServer,
                AccountDeploymentId = mode == ServerMode.Enterprise ? "deployment" : "",
                AutomaticUpdateChecks = false,
                ConnectDeviceId = "123456789",
                ConnectByDeviceId = true,
            };
            if (mode == ServerMode.Forward)
                settings.ServerKeyBlobs[profile.CredentialScope] = "test:access-key";

            using (var app = new MainViewModel(settings))
            {
                Assert.True(app.Preferences.UseServer);
                Assert.Equal(mode != ServerMode.Forward, app.Preferences.AccountSignedIn);
                app.Preferences.UseServer = false;
                Assert.False(app.Preferences.RelayEnabled);
                Assert.False(app.RemoteSession.ConnectByDeviceId);
            }

            var persisted = ControlSettings.Load();
            Assert.Equal(address, persisted.EffectiveServer.Address);
            Assert.Equal(mode, persisted.LastServerMode);
            if (mode != ServerMode.Forward)
                Assert.Equal("test:account-token", persisted.AccountTokenBlob);
            if (mode != ServerMode.Enterprise)
                Assert.Equal("test:access-key", persisted.ServerKeyBlobs[profile.CredentialScope]);
            using var restarted = new MainViewModel(persisted);
            var preferences = restarted.Preferences;
            Assert.False(preferences.UseServer);
            Assert.False(preferences.RelayEnabled);
            Assert.False(preferences.AccountSignedIn);
            Assert.False(restarted.RemoteSession.ConnectByDeviceId);
            preferences.UseServer = true;

            Assert.Equal(profile, preferences.Server);
            Assert.True(preferences.RelayEnabled);
            Assert.Equal(mode != ServerMode.Forward, preferences.AccountSignedIn);
            if (mode != ServerMode.Enterprise)
                Assert.Equal("access-key", preferences.RelayKey);
        }
        finally
        {
            SecretStore.Current = previousStore;
            Environment.SetEnvironmentVariable(variable, previousDirectory);
            directory.Delete(recursive: true);
        }
    }

    private sealed class TestSecretStore : ISecretStore
    {
        public string Protect(string plaintext) => "test:" + plaintext;
        public string? Unprotect(string blob) => blob.StartsWith("test:", StringComparison.Ordinal) ? blob[5..] : null;
    }
}
