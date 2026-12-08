using System.ComponentModel;
using Avalonia;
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
            previous.RemoteSession.PropertyChanged -= OnSessionPropertyChanged;
        }
        _vm = DataContext as MainViewModel;
        if (_vm is { } current)
        {
            current.PropertyChanged += OnViewModelPropertyChanged;
            current.RemoteSession.PropertyChanged += OnSessionPropertyChanged;
        }
        ApplyWindowChrome();
    }

    protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
    {
        base.OnAttachedToVisualTree(e);
        _window = TopLevel.GetTopLevel(this) as Window;
        ApplyWindowChrome();
    }

    protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
    {
        base.OnDetachedFromVisualTree(e);
        _window = null;
    }

    // Window transparency is only wanted while the control center shows its
    // vibrancy sidebar. A translucent top-level window would composite the
    // native video child window against a layered surface, so a running session
    // turns it off.
    private void ApplyWindowChrome()
    {
        if (_window is null)
            return;
        var translucent = _vm?.RemoteSession.InSession != true;
        _window.TransparencyLevelHint = translucent
            ? [WindowTransparencyLevel.AcrylicBlur, WindowTransparencyLevel.Blur, WindowTransparencyLevel.None]
            : [WindowTransparencyLevel.None];
    }

    private void OnSessionPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(SessionViewModel.InSession))
            ApplyWindowChrome();
    }

    private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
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
