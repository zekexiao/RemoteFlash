using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using RemoteFlash.App.Views;
using RemoteFlash.Native;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class SessionMenuTests
{
    [Theory]
    [InlineData(0, StandardCursorType.Arrow)]
    [InlineData(1, StandardCursorType.Ibeam)]
    [InlineData(2, StandardCursorType.Wait)]
    [InlineData(3, StandardCursorType.Cross)]
    [InlineData(4, StandardCursorType.Hand)]
    [InlineData(5, StandardCursorType.No)]
    [InlineData(6, StandardCursorType.SizeAll)]
    [InlineData(7, StandardCursorType.SizeNorthSouth)]
    [InlineData(8, StandardCursorType.SizeWestEast)]
    [InlineData(9, StandardCursorType.TopLeftCorner)]
    [InlineData(10, StandardCursorType.TopRightCorner)]
    [InlineData(11, StandardCursorType.AppStarting)]
    [InlineData(12, StandardCursorType.Help)]
    [InlineData(13, StandardCursorType.UpArrow)]
    [InlineData(255, StandardCursorType.Arrow)]
    public void RemotePointerUsesTheHostShape(int shape, StandardCursorType expected)
    {
        Assert.Equal(expected, SessionView.RemotePointerCursorType(new CursorSnapshot(0.5, 0.5, true, shape), true));
    }

    [Fact]
    public void RemotePointerDistinguishesHiddenFromNotYetReceived()
    {
        Assert.Equal(StandardCursorType.None,
            SessionView.RemotePointerCursorType(new CursorSnapshot(0.5, 0.5, false, 4), true));
        Assert.Null(SessionView.RemotePointerCursorType(null, true));
    }

    [Fact]
    public void WatchModeKeepsAnArrowWhenTheHostPointerIsHidden()
    {
        Assert.Equal(StandardCursorType.Arrow,
            SessionView.RemotePointerCursorType(new CursorSnapshot(1, 0.5, false, 4), false));
    }

    [Fact]
    public async Task RepeatedRemoteTextIsAppliedIfLocalClipboardWasCleared()
    {
        var filter = new SessionView.ClipboardEchoFilter();
        (ClipboardMode Mode, string Hash)? current = (ClipboardMode.Text, "X");
        var remote = current.Value;
        filter.Remember(remote);

        Assert.False(await filter.NeedsRemoteApplyAsync(remote, () => Task.FromResult(current)));
        current = null;
        Assert.True(await filter.NeedsRemoteApplyAsync(remote, () => Task.FromResult(current)));
    }

    [Fact]
    public void RecopyingReceivedImageAfterSendingAnotherIsNotAnEcho()
    {
        var filter = new SessionView.ClipboardEchoFilter();
        var a = (ClipboardMode.Png, "A");
        var b = (ClipboardMode.Png, "B");

        filter.Remember(a);
        Assert.False(filter.IsNew(a));
        Assert.True(filter.IsNew(b));
        filter.Remember(b);
        Assert.False(filter.IsNew(b));
        Assert.True(filter.IsNew(a));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ClipboardSyncMenuItemShowsCurrentStateAndChangesItOnClick(bool enabled)
    {
        var preference = enabled;
        var item = SessionView.CreateClipboardSyncMenuItem(preference, value => preference = value);

        Assert.Equal(Strings.SyncClipboard, item.Header);
        Assert.Equal(MenuItemToggleType.CheckBox, item.ToggleType);
        Assert.Equal(enabled, item.IsChecked);
        item.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
        Assert.Equal(!enabled, preference);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void RemoteCursorMenuItemShowsCurrentStateAndChangesItOnClick(bool visible)
    {
        var currentVisibility = visible;
        var item = SessionView.CreateRemoteCursorMenuItem(currentVisibility, value => currentVisibility = value);

        Assert.Equal(Strings.ShowRemoteCursor, item.Header);
        Assert.Equal(MenuItemToggleType.CheckBox, item.ToggleType);
        Assert.Equal(visible, item.IsChecked);
        item.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
        Assert.Equal(!visible, currentVisibility);
    }
}
