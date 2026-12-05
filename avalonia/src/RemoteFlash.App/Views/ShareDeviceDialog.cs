using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace RemoteFlash.App.Views;

public sealed record ShareDeviceResult(string Email, string Permission);

// Small modal for sharing one account device. Kept code-only like
// ConfirmDialog so the shared UI does not depend on a desktop-only dialog API.
public sealed class ShareDeviceDialog : Window
{
    private readonly TextBox _email;
    private readonly ComboBox _permission;
    private readonly TextBlock _error;

    private ShareDeviceDialog(string deviceId)
    {
        Title = "分享设备";
        Width = 440;
        SizeToContent = SizeToContent.Height;
        CanResize = false;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        Background = new SolidColorBrush(Color.Parse("#FFFFFF"));

        _email = new TextBox { PlaceholderText = "对方账号邮箱" };
        _permission = new ComboBox
        {
            // Master records "view" shares, but the host does not enforce
            // read-only input yet. Do not offer a permission the data plane
            // cannot honor.
            ItemsSource = new[] { "control" },
            SelectedIndex = 0,
            HorizontalAlignment = HorizontalAlignment.Stretch,
        };
        _error = new TextBlock
        {
            Foreground = new SolidColorBrush(Color.Parse("#E5484D")),
            TextWrapping = TextWrapping.Wrap,
        };

        var cancel = new Button { Content = "取消", HorizontalContentAlignment = HorizontalAlignment.Center };
        cancel.Click += (_, _) => Close(null);
        var accept = new Button
        {
            Content = "分享",
            Classes = { "primary" },
            HorizontalContentAlignment = HorizontalAlignment.Center,
        };
        accept.Click += (_, _) =>
        {
            var email = _email.Text?.Trim() ?? "";
            if (email.Length == 0)
            {
                _error.Text = "请输入对方账号邮箱";
                return;
            }
            Close(new ShareDeviceResult(email, _permission.SelectedItem as string ?? "control"));
        };

        Content = new StackPanel
        {
            Margin = new Thickness(24),
            Spacing = 16,
            Children =
            {
                new TextBlock
                {
                    Text = "分享设备",
                    FontSize = 18,
                    FontWeight = FontWeight.SemiBold,
                    Foreground = new SolidColorBrush(Color.Parse("#1F2329")),
                },
                new TextBlock
                {
                    Text = $"设备 {deviceId}",
                    Foreground = new SolidColorBrush(Color.Parse("#6B7280")),
                },
                new StackPanel
                {
                    Spacing = 6,
                    Children =
                    {
                        new TextBlock { Text = "对方账号邮箱" },
                        _email,
                    },
                },
                new StackPanel
                {
                    Spacing = 6,
                    Children =
                    {
                        new TextBlock { Text = "权限（当前仅支持控制）" },
                        _permission,
                    },
                },
                _error,
                new StackPanel
                {
                    Orientation = Orientation.Horizontal,
                    Spacing = 10,
                    HorizontalAlignment = HorizontalAlignment.Right,
                    Children = { cancel, accept },
                },
            },
        };
    }

    public static async Task<ShareDeviceResult?> ShowAsync(Window owner, string deviceId)
    {
        var dialog = new ShareDeviceDialog(deviceId);
        return await dialog.ShowDialog<ShareDeviceResult?>(owner);
    }
}
