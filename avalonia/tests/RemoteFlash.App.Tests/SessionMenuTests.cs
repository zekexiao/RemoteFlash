using Avalonia.Controls;
using Avalonia.Interactivity;
using RemoteFlash.App.Views;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class SessionMenuTests
{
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
