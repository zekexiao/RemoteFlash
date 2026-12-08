using System.Text.Json;
using RemoteFlash.App.Services;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class ReleaseUpdatesTests
{
    [Theory]
    [InlineData("v0.3.10", "0.3.9", true)]
    [InlineData("v0.10.0", "0.9.99", true)]
    [InlineData("v1.0.0", "0.99.99", true)]
    [InlineData("v0.3.0", "0.3.0", false)]
    [InlineData("v0.3.9", "0.3.10", false)]
    [InlineData("v0.4.0-rc.1", "0.3.0", false)]
    [InlineData("v0.04.0", "0.3.0", false)]
    [InlineData("v0.4", "0.3.0", false)]
    [InlineData("0.4.0", "0.3.0", false)]
    public void SelectsOnlyNewerStableVersions(string tag, string current, bool expected)
    {
        Assert.Equal(expected, ReleaseUpdates.Select(Payload(tag), current, windowsX64: false) is not null);
    }

    [Theory]
    [InlineData(true, false)]
    [InlineData(false, true)]
    public void IgnoresDraftsAndPrereleases(bool draft, bool prerelease)
    {
        Assert.Null(ReleaseUpdates.Select(Payload(draft: draft, prerelease: prerelease), "0.3.0", windowsX64: true));
    }

    [Fact]
    public void SelectsExactWindowsInstallerAndChecksumFromTrustedRepository()
    {
        var update = Assert.IsType<AvailableRelease>(ReleaseUpdates.Select(
            Payload(assets:
            [
                ("remoteflash-0.4.0-arm64.apk", "uploaded"),
                ("remoteflash-0.3.0-setup.exe", "uploaded"),
                ("remoteflash-0.4.0-setup.exe", "uploaded"),
                ("remoteflash-0.4.0-setup.exe.sha256", "uploaded")
            ]), "0.3.0", windowsX64: true));

        Assert.Equal("https://github.com/zekexiao/remoteflash/releases/download/v0.4.0/remoteflash-0.4.0-setup.exe",
            update.Installer?.AbsoluteUri);
        Assert.Equal(update.Installer?.AbsoluteUri + ".sha256", update.Checksum?.AbsoluteUri);
    }

    [Theory]
    [InlineData(true, "remoteflash-0.3.0-setup.exe.sha256", "uploaded")]
    [InlineData(true, "remoteflash-0.4.0-setup.exe.sha256", "starter")]
    [InlineData(false, "remoteflash-0.4.0-setup.exe.sha256", "uploaded")]
    public void FallsBackToReleasePageForMissingAssetsOrOtherPlatforms(bool windows, string name, string state)
    {
        var update = Assert.IsType<AvailableRelease>(ReleaseUpdates.Select(
            Payload(assets: [("remoteflash-0.4.0-setup.exe", "uploaded"), (name, state)]), "0.3.0", windows));

        Assert.Null(update.Installer);
        Assert.Null(update.Checksum);
        Assert.Equal("https://github.com/zekexiao/remoteflash/releases/tag/v0.4.0", update.Page.AbsoluteUri);
    }

    private static string Payload(string tag = "v0.4.0", bool draft = false, bool prerelease = false,
        (string Name, string State)[]? assets = null) =>
        JsonSerializer.Serialize(new
        {
            tag_name = tag,
            draft,
            prerelease,
            assets = (assets ?? []).Select(asset => new
            {
                name = asset.Name,
                state = asset.State,
                browser_download_url = "https://example.invalid/setup.exe"
            })
        });
}
