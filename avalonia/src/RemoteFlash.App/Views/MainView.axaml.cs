using System.ComponentModel;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Input.Platform;
using Avalonia.Interactivity;
using Avalonia.Platform;
using Avalonia.Threading;
using Avalonia.VisualTree;
using RemoteFlash.App.ViewModels;

namespace RemoteFlash.App.Views;

public partial class MainView : UserControl
{
    private MainViewModel? _vm;
    private Window? _window;

    public MainView()
    {
        InitializeComponent();
    }

    protected override void OnDataContextChanged(EventArgs e)
    {
        base.OnDataContextChanged(e);
        if (_vm is { } previous)
        {
            previous.PropertyChanged -= OnViewModelPropertyChanged;
        }
        _vm = DataContext as MainViewModel;
        if (_vm is { } current)
        {
            current.PropertyChanged += OnViewModelPropertyChanged;
        }
        ApplyWindowChrome();
    }

    protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
    {
        base.OnAttachedToVisualTree(e);
        _window = TopLevel.GetTopLevel(this) as Window;
        if (_window is not null)
            _window.PropertyChanged += OnMainWindowPropertyChanged;
        ApplyWindowChrome();
    }

    protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
    {
        base.OnDetachedFromVisualTree(e);
        if (_window is not null)
            _window.PropertyChanged -= OnMainWindowPropertyChanged;
        _window = null;
    }

    // Window transparency is only wanted while the control center shows its
    // vibrancy sidebar. A translucent top-level window would composite the
    // native video child window against a layered surface, so a selected
    // session tab turns it off.
    private void ApplyWindowChrome()
    {
        UpdateWindowChromeVisibility();
        if (_window is null)
            return;
        var translucent = _vm?.ActiveSession is null;
        _window.TransparencyLevelHint = translucent
            ? [WindowTransparencyLevel.AcrylicBlur, WindowTransparencyLevel.Blur, WindowTransparencyLevel.None]
            : [WindowTransparencyLevel.None];
    }

    private void OnMainWindowPropertyChanged(object? sender, AvaloniaPropertyChangedEventArgs e)
    {
        if (e.Property == Window.WindowStateProperty)
            UpdateWindowChromeVisibility();
    }

    private void UpdateWindowChromeVisibility()
    {
        var desktopWindow = _window is not null && !OperatingSystem.IsAndroid();
        var fullScreen = _window?.WindowState == WindowState.FullScreen;
        var maximized = _window?.WindowState == WindowState.Maximized;
        TitleBarContainer.IsVisible = !desktopWindow || !fullScreen;
        CaptionButtons.IsVisible = desktopWindow && !fullScreen;
        MaximizeIcon.IsVisible = !maximized;
        RestoreIcon.IsVisible = maximized;
        var maximizeText = maximized ? Strings.Restore : Strings.Maximize;
        ToolTip.SetTip(CaptionMaximizeButton, maximizeText);
        AutomationProperties.SetName(CaptionMaximizeButton, maximizeText);
    }

    private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(MainViewModel.ActiveSession))
        {
            ApplyWindowChrome();
            return;
        }
        if (e.PropertyName != nameof(MainViewModel.SheetVisible) || _vm is not { SheetVisible: true })
            return;
        // Focus the field the sheet asks for, once it has been laid out.
        var sheet = _vm;
        Dispatcher.UIThread.Post(() =>
        {
            if (sheet is not { SheetVisible: true })
                return;
            if (sheet.SheetIsConnect)
                SheetPassword.Focus();
            else if (sheet.SheetIsQuick)
                SheetQuickPassword.Focus();
            else if (sheet.SheetIsShare)
                SheetEmail.Focus();
        }, DispatcherPriority.Input);
    }

    private void CaptionMinimize_Click(object? sender, RoutedEventArgs e)
    {
        if (_window is not null)
            _window.WindowState = WindowState.Minimized;
        e.Handled = true;
    }

    private void CaptionMaximize_Click(object? sender, RoutedEventArgs e)
    {
        if (_window is not null)
        {
            _window.WindowState = _window.WindowState == WindowState.Maximized
                ? WindowState.Normal
                : WindowState.Maximized;
        }
        e.Handled = true;
    }

    private void CaptionClose_Click(object? sender, RoutedEventArgs e)
    {
        _window?.Close();
        e.Handled = true;
    }

    private void SessionTab_PointerPressed(object? sender, PointerPressedEventArgs e)
    {
        if (sender is not Control { DataContext: SessionViewModel session } tab || _vm is not { } vm)
            return;
        var kind = e.GetCurrentPoint(tab).Properties.PointerUpdateKind;
        if (kind == PointerUpdateKind.MiddleButtonPressed)
            vm.ConfirmDisconnect(session);
        else if (kind == PointerUpdateKind.LeftButtonPressed)
            vm.ActivateSession(session);
        e.Handled = true;
    }

    private void SessionTabClose_Click(object? sender, RoutedEventArgs e)
    {
        if (sender is Control { DataContext: SessionViewModel session })
            _vm?.ConfirmDisconnect(session);
        e.Handled = true;
    }

    private void SheetInput_KeyDown(object? sender, KeyEventArgs e)
    {
        if (e.Key != Key.Enter)
            return;
        _vm?.SheetPrimaryCommand.Execute(null);
        e.Handled = true;
    }

    private async void PasteShareLink_Click(object? sender, RoutedEventArgs e)
    {
        var clipboard = TopLevel.GetTopLevel(this)?.Clipboard;
        if (clipboard is null || _vm is not { } vm)
            return;
        var text = await clipboard.TryGetTextAsync();
        if (string.IsNullOrEmpty(text))
        {
            vm.SheetError = Strings.NoTextOnTheLocalClipboard;
            return;
        }
        if (!vm.ApplyShareLink(text))
            vm.SheetError = Strings.ClipboardLinkInvalid;
    }
}
