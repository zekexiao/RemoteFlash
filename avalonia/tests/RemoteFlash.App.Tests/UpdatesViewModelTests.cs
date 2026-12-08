using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class UpdatesViewModelTests
{
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task ManualCheckWorksWithAutomaticChecksOffAndUsesUpdateProxy(bool useUpdateProxy)
    {
        var settings = new ControlSettings
        {
            AutomaticUpdateChecks = false,
            UseAppProxy = !useUpdateProxy,
            UseUpdateProxy = useUpdateProxy,
            ProxyAddress = "http://localhost:8080"
        };
        var response = new TaskCompletionSource<AvailableRelease?>(TaskCreationOptions.RunContinuationsAsynchronously);
        using var updates = new UpdatesViewModel(settings, "1.0.0", (currentVersion, _, proxy, _) =>
        {
            Assert.Equal("1.0.0", currentVersion);
            Assert.Equal(useUpdateProxy, proxy.Enabled);
            if (useUpdateProxy)
                Assert.Equal(settings.ProxyAddress, proxy.Address);
            return response.Task;
        });
        updates.Start();
        Assert.Empty(updates.CheckStatus);

        var command = updates.CheckForUpdatesCommand;
        Assert.True(command.CanExecute(null));
        var check = command.ExecuteAsync(null);
        Assert.Equal(Strings.CheckingForUpdates, updates.CheckStatus);
        Assert.False(command.CanExecute(null));

        response.SetResult(null);
        await check;

        Assert.True(command.CanExecute(null));
        Assert.Equal(Strings.YouAreUpToDate, updates.CheckStatus);
        Assert.False(updates.HasUpdate);
    }

    [Fact]
    public async Task ManualCheckReportsAvailableVersionAndPublishesRelease()
    {
        var release = new AvailableRelease(new Version(2, 0, 0), new Uri("https://example.com/releases"), null, null);
        using var updates = new UpdatesViewModel(new ControlSettings { AutomaticUpdateChecks = false }, "1.0.0",
            (_, _, _, _) => Task.FromResult<AvailableRelease?>(release));

        await updates.CheckForUpdatesCommand.ExecuteAsync(null);

        Assert.Equal(Strings.Format(Strings.UpdateAvailable, release.Version), updates.CheckStatus);
        Assert.True(updates.HasUpdate);
        Assert.Same(release, updates.Release);
    }

    [Fact]
    public async Task ManualCheckReportsFailureAndCanBeRetried()
    {
        var attempts = 0;
        using var updates = new UpdatesViewModel(new ControlSettings { AutomaticUpdateChecks = false }, "1.0.0",
            (_, _, _, _) => ++attempts == 1
                ? Task.FromException<AvailableRelease?>(new HttpRequestException())
                : Task.FromResult<AvailableRelease?>(null));

        await updates.CheckForUpdatesCommand.ExecuteAsync(null);
        Assert.Equal(Strings.UpdateCheckFailed, updates.CheckStatus);
        Assert.True(updates.CheckForUpdatesCommand.CanExecute(null));

        await updates.CheckForUpdatesCommand.ExecuteAsync(null);
        Assert.Equal(Strings.YouAreUpToDate, updates.CheckStatus);
    }
}
