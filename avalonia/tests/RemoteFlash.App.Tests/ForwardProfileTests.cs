using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;
using RemoteFlash.Native;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class ForwardProfileTests
{
    [Theory]
    [InlineData(ServerMode.Enterprise, "", "deployment", true, true)]
    [InlineData(ServerMode.Enterprise, "", "deployment", false, false)]
    [InlineData(ServerMode.Enterprise, "", "", true, false)]
    [InlineData(ServerMode.Enterprise, "deployment", "deployment", false, true)]
    [InlineData(ServerMode.Enterprise, "deployment", "other", true, false)]
    [InlineData(ServerMode.Legacy, "", "", false, true)]
    [InlineData(ServerMode.Legacy, "deployment", "", false, false)]
    public void OnlyCertificateRefreshCanAdoptAnUnboundEnrollment(
        ServerMode mode, string enrolled, string current, bool allowMigrated, bool matches)
    {
        Assert.Equal(matches, SettingsViewModel.EnrollmentMatchesServer(mode, enrolled, current, allowMigrated));
    }

    [Theory]
    [InlineData(ServerMode.Legacy, true)]
    [InlineData(ServerMode.Enterprise, false)]
    public void AccountDeviceEmailShareIsLegacyOnly(ServerMode mode, bool canShare)
    {
        var device = new DeviceEntry
        {
            Account = new AccountDevice("123456789", "Host", true, "control", null),
            ServerMode = mode,
        };
        Assert.Equal(canShare, device.CanShare);
    }

    [Fact]
    public void DefaultIsDirectAndConfiguredLegacyDoesNotBecomeForwardByPort()
    {
        Assert.Equal(ServerMode.DirectIp, new ControlSettings().EffectiveServer.Mode);
        Assert.Equal(ServerMode.Legacy, new ControlSettings { RelayAddress = "example.com:47811" }.EffectiveServer.Mode);
        Assert.True(RelayLinkFormat.TryParse("example.com:47811#legacy-key", out var link, out _));
        Assert.Equal(ServerMode.Legacy, link.Mode);
    }

    [Fact]
    public void TypedLinksUseTheirOwnDefaultPortAndNeverExportSecrets()
    {
        Assert.True(RelayLinkFormat.TryParse("remoteflash://forward?host=EXAMPLE.com.&key=imported", out var link, out _));
        Assert.Equal("imported", link.Key);
        var server = new ServerProfile(link.Mode, link.Address);
        Assert.Equal(ServerMode.Forward, server.Mode);
        Assert.Equal("example.com:47811", server.Endpoint);
        Assert.Equal("", server.AccountServer);
        Assert.Equal("remoteflash://forward?host=example.com&port=47811", RelayLinkFormat.Format(server));
        Assert.False(RelayLinkFormat.TryParse("remoteflash://enterprise?host=example.com&key=invalid", out _, out _));
    }

    [Fact]
    public void ProfilesAreScopedByCanonicalForwardEndpointAndVerifiedEnterpriseId()
    {
        var forward = new ServerProfile(ServerMode.Forward, "EXAMPLE.com.:47811");
        var elsewhere = forward with { Address = "example.com:47812" };
        Assert.Equal("forward:example.com:47811#123456789", forward.PasswordScope("123456789", ""));
        Assert.NotEqual(forward.CredentialScope, elsewhere.CredentialScope);
        var enterprise = new ServerProfile(ServerMode.Enterprise, "example.com", "https://accounts.example.com:8443");
        Assert.Equal("https://accounts.example.com:8443", enterprise.AccountServer);
        Assert.Equal("", (enterprise with { AccountOrigin = "http://accounts.example.com" }).AccountServer);
        Assert.Equal("", enterprise.PasswordScope("123456789", ""));
        Assert.NotEqual(enterprise.PasswordScope("123456789", "deployment-a"),
                        enterprise.PasswordScope("123456789", "deployment-b"));
    }
}
