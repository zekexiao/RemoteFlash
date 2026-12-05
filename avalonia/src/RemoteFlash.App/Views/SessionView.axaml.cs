using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using Avalonia.Threading;
using Avalonia.VisualTree;
using RemoteFlash.App.ViewModels;
using RemoteFlash.Native;

namespace RemoteFlash.App.Views;

public partial class SessionView : UserControl
{
    private readonly HashSet<int> _heldUsages = new();
    private readonly DispatcherTimer _clipboardTimer = new() { Interval = TimeSpan.FromMilliseconds(500) };
    private Window? _window;
    private bool _windowActive;
    private bool _keyboardCapture;
    private bool _clipboardBusy;
    private bool _wasInSession;
    private string _lastRemoteClipboard = "";
    private string _lastSentClipboard = "";

    public SessionView()
    {
        InitializeComponent();
        _clipboardTimer.Tick += OnClipboardTick;
    }

    private MainViewModel? Vm => DataContext as MainViewModel;

    protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
    {
        base.OnAttachedToVisualTree(e);
        if (VideoSlot.Content is null && VideoHostFactory.Create is { } create && Vm is { } vm)
            VideoSlot.Content = create(vm.Session);
        _window = TopLevel.GetTopLevel(this) as Window;
        if (_window is not null)
        {
            _window.Deactivated += OnWindowDeactivated;
            _window.Activated += OnWindowActivated;
            _windowActive = _window.IsActive;
        }
        _clipboardTimer.Start();
    }

    protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
    {
        _clipboardTimer.Stop();
        SetKeyboardCapture(false);
        if (_window is not null)
        {
            _window.Deactivated -= OnWindowDeactivated;
            _window.Activated -= OnWindowActivated;
        }
        _window = null;
        if (VideoSlot.Content is IDisposable disposable)
            disposable.Dispose();
        VideoSlot.Content = null;
        _heldUsages.Clear();
        base.OnDetachedFromVisualTree(e);
    }

    private void OnWindowDeactivated(object? sender, EventArgs e)
    {
        _windowActive = false;
        _heldUsages.Clear();
        SetKeyboardCapture(false);
        Vm?.Session.ReleaseAll();
    }

    private void OnWindowActivated(object? sender, EventArgs e)
    {
        _windowActive = true;
        UpdateKeyboardCapture();
    }

    private async void OnClipboardTick(object? sender, EventArgs e)
    {
        if (_clipboardBusy)
            return;
        if (Vm is not { InSession: true } vm)
        {
            if (_wasInSession)
            {
                _lastRemoteClipboard = "";
                _lastSentClipboard = "";
            }
            _wasInSession = false;
            return;
        }
        if (!_wasInSession)
        {
            _lastRemoteClipboard = "";
            _lastSentClipboard = "";
            _wasInSession = true;
        }

        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
            return;
        _clipboardBusy = true;
        try
        {
            // Host -> local. Only the newest pending version matters.
            string? remote = null;
            while (vm.TakeRemoteClipboard() is { } next)
                remote = next;
            if (remote is not null && remote != _lastSentClipboard)
            {
                await clipboard.SetTextAsync(remote);
                _lastRemoteClipboard = remote;
            }

            // Local -> host, excluding the version we just applied.
            var local = await clipboard.TryGetTextAsync();
            if (!string.IsNullOrEmpty(local) && local != _lastRemoteClipboard && local != _lastSentClipboard &&
                vm.SendClipboard(local) == 1)
                _lastSentClipboard = local;
        }
        catch (Exception)
        {
            // Clipboard access can fail while the OS clipboard is owned by
            // another process; retry on the next tick.
        }
        finally
        {
            _clipboardBusy = false;
        }
    }

    private void VideoArea_GotFocus(object? sender, FocusChangedEventArgs e) => UpdateKeyboardCapture();

    private void UpdateKeyboardCapture()
    {
        var want = Vm?.InSession == true && _windowActive && VideoArea.IsFocused;
        SetKeyboardCapture(want);
    }

    private void SetKeyboardCapture(bool enabled)
    {
        if (_keyboardCapture == enabled)
            return;
        _keyboardCapture = enabled;
        Vm?.Session.SetKeyboardCapture(enabled);
    }

    private (double X, double Y)? MapPoint(Point point)
    {
        var vm = Vm;
        if (vm is null)
            return null;
        var videoWidth = vm.Session.Stats.VideoWidth;
        var videoHeight = vm.Session.Stats.VideoHeight;
        if (videoWidth <= 0 || videoHeight <= 0)
            return null;

        var size = VideoArea.Bounds.Size;
        if (size.Width <= 0 || size.Height <= 0)
            return null;

        // The native renderer letterboxes the picture; map the pointer to the
        // visible picture rect, not the whole control.
        var scale = Math.Min(size.Width / videoWidth, size.Height / videoHeight);
        var pictureWidth = videoWidth * scale;
        var pictureHeight = videoHeight * scale;
        var offsetX = (size.Width - pictureWidth) / 2;
        var offsetY = (size.Height - pictureHeight) / 2;
        var x = (point.X - offsetX) / pictureWidth;
        var y = (point.Y - offsetY) / pictureHeight;
        return (Math.Clamp(x, 0, 1), Math.Clamp(y, 0, 1));
    }

    private static int ButtonFor(PointerUpdateKind kind) => kind switch
    {
        PointerUpdateKind.LeftButtonPressed or PointerUpdateKind.LeftButtonReleased => 0,
        PointerUpdateKind.RightButtonPressed or PointerUpdateKind.RightButtonReleased => 1,
        PointerUpdateKind.MiddleButtonPressed or PointerUpdateKind.MiddleButtonReleased => 2,
        PointerUpdateKind.XButton1Pressed or PointerUpdateKind.XButton1Released => 3,
        PointerUpdateKind.XButton2Pressed or PointerUpdateKind.XButton2Released => 4,
        _ => -1,
    };

    private void VideoArea_PointerPressed(object? sender, PointerPressedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        VideoArea.Focus();
        e.Pointer.Capture(VideoArea);
        var point = e.GetCurrentPoint(VideoArea);
        if (MapPoint(point.Position) is not { } p)
            return;
        var button = ButtonFor(point.Properties.PointerUpdateKind);
        if (button >= 0)
            vm.Session.MouseButton(button, true, p.X, p.Y);
    }

    private void VideoArea_PointerMoved(object? sender, PointerEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        if (MapPoint(e.GetPosition(VideoArea)) is { } p)
            vm.Session.MouseMove(p.X, p.Y);
    }

    private void VideoArea_PointerReleased(object? sender, PointerReleasedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var point = e.GetCurrentPoint(VideoArea);
        var button = ButtonFor(point.Properties.PointerUpdateKind);
        if (button >= 0 && MapPoint(point.Position) is { } p)
            vm.Session.MouseButton(button, false, p.X, p.Y);
        e.Pointer.Capture(null);
    }

    private void VideoArea_PointerWheelChanged(object? sender, PointerWheelEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var point = e.GetCurrentPoint(VideoArea);
        if (MapPoint(point.Position) is not { } p)
            return;
        // The session speaks 120-unit wheel clicks, like Windows.
        var dx = (int)Math.Round(e.Delta.X * 120);
        var dy = (int)Math.Round(e.Delta.Y * 120);
        if (dx != 0 || dy != 0)
            vm.Session.Wheel(dx, dy, p.X, p.Y);
        e.Handled = true;
    }

    private void VideoArea_KeyDown(object? sender, KeyEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var usage = PhysicalKeyMap.ToHidUsage(e.PhysicalKey);
        if (usage == 0)
            return;
        if (_heldUsages.Add(usage))
            vm.Session.KeyHid(PhysicalKeyMap.KeyboardPage, usage, true);
        e.Handled = true;
    }

    private void VideoArea_KeyUp(object? sender, KeyEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var usage = PhysicalKeyMap.ToHidUsage(e.PhysicalKey);
        if (usage == 0)
            return;
        if (_heldUsages.Remove(usage))
            vm.Session.KeyHid(PhysicalKeyMap.KeyboardPage, usage, false);
        e.Handled = true;
    }

    private void VideoArea_TextInput(object? sender, TextInputEventArgs e)
    {
        // Soft keyboards do not produce physical key events; committed text is
        // how the host receives input from a phone or tablet.
        if (!OperatingSystem.IsAndroid())
            return;
        if (Vm is { } vm && !string.IsNullOrEmpty(e.Text))
            vm.Session.PostText(e.Text);
        e.Handled = true;
    }

    private void VideoArea_LostFocus(object? sender, RoutedEventArgs e)
    {
        _heldUsages.Clear();
        Vm?.Session.ReleaseAll();
    }

    private void RequestKeyFrame_Click(object? sender, RoutedEventArgs e) => Vm?.Session.RequestKeyFrame();

    private void FullScreen_Click(object? sender, RoutedEventArgs e)
    {
        if (_window is null)
            return;
        _window.WindowState = _window.WindowState == WindowState.FullScreen
            ? WindowState.Normal
            : WindowState.FullScreen;
    }

    private async void SendFile_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var top = TopLevel.GetTopLevel(this);
        if (top?.StorageProvider is not { } storage)
            return;
        try
        {
            var files = await storage.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = "选择要发送到主机的文件",
                AllowMultiple = false,
            });
            if (files.Count == 0)
                return;
            var path = files[0].TryGetLocalPath();
            if (string.IsNullOrEmpty(path))
            {
                vm.ReportStatus("无法读取本地文件路径");
                return;
            }
            vm.Session.SendFile(path);
            vm.ReportStatus("已加入发送队列");
        }
        catch (Exception)
        {
            vm.ReportStatus("无法打开文件选择器");
        }
    }

    private void ReleaseKeys_Click(object? sender, RoutedEventArgs e)
    {
        _heldUsages.Clear();
        Vm?.Session.ReleaseAll();
    }

    private async void Disconnect_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is { } vm)
            await vm.DisconnectCommand.ExecuteAsync(null);
    }

    private async void CopyClipboard_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var text = vm.TakeRemoteClipboard();
        if (text is null)
        {
            vm.ReportStatus("尚未收到远端剪贴板文本");
            return;
        }
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
        {
            vm.ReportStatus("当前平台没有剪贴板");
            return;
        }
        await clipboard.SetTextAsync(text);
        vm.ReportStatus(text.Length == 0 ? "已按远端清空剪贴板" : "已复制远端剪贴板");
    }

    private async void SendClipboard_Click(object? sender, RoutedEventArgs e)
    {
        if (Vm is not { } vm)
            return;
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null)
        {
            vm.ReportStatus("当前平台没有剪贴板");
            return;
        }
        var text = await clipboard.TryGetTextAsync();
        if (string.IsNullOrEmpty(text))
        {
            vm.ReportStatus("本机剪贴板没有文本");
            return;
        }
        vm.ReportStatus(vm.SendClipboard(text) switch
        {
            1 => "文本已加入发送队列",
            -1 => "文本超过 56 KiB 上限",
            _ => "会话未连接或未获授权",
        });
    }
}
