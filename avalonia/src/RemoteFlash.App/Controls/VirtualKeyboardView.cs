using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using RemoteFlash.Native;

namespace RemoteFlash.App.Controls;

// On-screen PC keyboard for Android. Scan codes are Set-1; extended keys carry
// 0xE0 in the high byte, matching the host injector. Modifiers are sticky:
// arming Ctrl and then tapping C sends Ctrl+C once and disarms.
public sealed class VirtualKeyboardView : UserControl
{
    private const int ScanEsc = 0x01;
    private const int ScanBackspace = 0x0E;
    private const int ScanTab = 0x0F;
    private const int ScanEnter = 0x1C;
    private const int ScanCtrl = 0x1D;
    private const int ScanShift = 0x2A;
    private const int ScanAlt = 0x38;
    private const int ScanSpace = 0x39;
    private const int ScanWin = 0xE05B;
    private const int ScanLeft = 0xE04B;
    private const int ScanUp = 0xE048;
    private const int ScanRight = 0xE04D;
    private const int ScanDown = 0xE050;
    private const int ScanDelete = 0xE053;

    private static readonly Dictionary<char, int> Letters = new()
    {
        ['q'] = 0x10, ['w'] = 0x11, ['e'] = 0x12, ['r'] = 0x13, ['t'] = 0x14,
        ['y'] = 0x15, ['u'] = 0x16, ['i'] = 0x17, ['o'] = 0x18, ['p'] = 0x19,
        ['a'] = 0x1E, ['s'] = 0x1F, ['d'] = 0x20, ['f'] = 0x21, ['g'] = 0x22,
        ['h'] = 0x23, ['j'] = 0x24, ['k'] = 0x25, ['l'] = 0x26, ['z'] = 0x2C,
        ['x'] = 0x2D, ['c'] = 0x2E, ['v'] = 0x2F, ['b'] = 0x30, ['n'] = 0x31,
        ['m'] = 0x32,
    };

    private static readonly (string Label, int[] Mods, int Key)[] Shortcuts =
    [
        ("Ctrl+C", [ScanCtrl], 0x2E),
        ("Ctrl+V", [ScanCtrl], 0x2F),
        ("Ctrl+X", [ScanCtrl], 0x2D),
        ("Ctrl+Z", [ScanCtrl], 0x2C),
        ("Ctrl+Y", [ScanCtrl], 0x15),
        ("Ctrl+A", [ScanCtrl], 0x1E),
        ("Ctrl+S", [ScanCtrl], 0x1F),
        ("Ctrl+F", [ScanCtrl], 0x21),
        ("Alt+Tab", [ScanAlt], ScanTab),
        ("Alt+F4", [ScanAlt], 0x3E),
        ("Ctrl+Shift+Esc", [ScanCtrl, ScanShift], ScanEsc),
        ("Win+D", [ScanWin], 0x20),
        ("Win+E", [ScanWin], 0x12),
        ("Win+R", [ScanWin], 0x13),
        ("Win+L", [ScanWin], 0x26),
        ("Win+Shift+S", [ScanWin, ScanShift], 0x1F),
    ];

    private readonly HashSet<int> _armed = [];
    private readonly Grid _root = new() { RowDefinitions = new("Auto,Auto"), RowSpacing = 4 };
    private readonly WrapPanel _keyboard = new() { Orientation = Orientation.Horizontal };
    private readonly WrapPanel _shortcutPanel = new() { Orientation = Orientation.Horizontal };
    private SessionController? _session;

    public VirtualKeyboardView()
    {
        Content = _root;
        _root.Children.Add(_keyboard);
        _root.Children.Add(_shortcutPanel);
        Grid.SetRow(_shortcutPanel, 1);
        BuildKeyboard();
        BuildShortcuts();
        _shortcutPanel.IsVisible = false;
    }

    public SessionController? Session
    {
        get => _session;
        set => _session = value;
    }

    public bool ShowShortcuts
    {
        get => _shortcutPanel.IsVisible;
        set
        {
            _keyboard.IsVisible = !value;
            _shortcutPanel.IsVisible = value;
        }
    }

    private Button Key(string label, int scan)
    {
        var button = new Button
        {
            Content = label,
            Tag = scan,
            Width = 34,
            Height = 34,
            Margin = new Thickness(2),
            Padding = new Thickness(0),
            FontSize = 11,
            HorizontalContentAlignment = HorizontalAlignment.Center,
            VerticalContentAlignment = VerticalAlignment.Center,
        };
        button.Click += (_, _) => Tap(scan);
        return button;
    }

    private ToggleButton Modifier(string label, int scan)
    {
        var button = new ToggleButton
        {
            Content = label,
            Width = 44,
            Height = 34,
            Margin = new Thickness(2),
            Padding = new Thickness(0),
            FontSize = 11,
            HorizontalContentAlignment = HorizontalAlignment.Center,
            VerticalContentAlignment = VerticalAlignment.Center,
        };
        button.IsCheckedChanged += (_, _) =>
        {
            if (button.IsChecked == true)
                _armed.Add(scan);
            else
                _armed.Remove(scan);
        };
        return button;
    }

    private void BuildKeyboard()
    {
        _keyboard.Children.Add(Key("Esc", ScanEsc));
        _keyboard.Children.Add(Key("Tab", ScanTab));
        _keyboard.Children.Add(Key("F1", 0x3B));
        _keyboard.Children.Add(Key("F2", 0x3C));
        _keyboard.Children.Add(Key("F3", 0x3D));
        _keyboard.Children.Add(Key("F4", 0x3E));
        _keyboard.Children.Add(Key("Del", ScanDelete));
        _keyboard.Children.Add(Key("⌫", ScanBackspace));

        foreach (var ch in "1234567890")
            _keyboard.Children.Add(Key(ch.ToString(), ch == '0' ? 0x0B : ch - '0' + 1));
        foreach (var ch in "qwertyuiop")
            _keyboard.Children.Add(Key(ch.ToString(), Letters[ch]));
        foreach (var ch in "asdfghjkl")
            _keyboard.Children.Add(Key(ch.ToString(), Letters[ch]));
        _keyboard.Children.Add(Key("⏎", ScanEnter));
        foreach (var ch in "zxcvbnm")
            _keyboard.Children.Add(Key(ch.ToString(), Letters[ch]));
        _keyboard.Children.Add(Key("←", ScanLeft));
        _keyboard.Children.Add(Key("↑", ScanUp));
        _keyboard.Children.Add(Key("↓", ScanDown));
        _keyboard.Children.Add(Key("→", ScanRight));

        _keyboard.Children.Add(Modifier("Ctrl", ScanCtrl));
        _keyboard.Children.Add(Modifier("Shift", ScanShift));
        _keyboard.Children.Add(Modifier("Alt", ScanAlt));
        _keyboard.Children.Add(Modifier("Win", ScanWin));
        _keyboard.Children.Add(Key("Space", ScanSpace));
    }

    private void BuildShortcuts()
    {
        foreach (var (label, mods, key) in Shortcuts)
        {
            var button = new Button
            {
                Content = label,
                Margin = new Thickness(3),
                Padding = new Thickness(10, 6),
                FontSize = 11,
            };
            button.Click += (_, _) => Combo(mods, key);
            _shortcutPanel.Children.Add(button);
        }
    }

    private void Tap(int scan)
    {
        if (_session is null)
            return;
        if (_armed.Count == 0)
        {
            _session.KeyScan(scan, true);
            _session.KeyScan(scan, false);
            return;
        }

        var mods = _armed.ToArray();
        foreach (var mod in mods)
            _session.KeyScan(mod, true);
        _session.KeyScan(scan, true);
        _session.KeyScan(scan, false);
        foreach (var mod in mods.Reverse())
            _session.KeyScan(mod, false);
        _armed.Clear();
        foreach (var child in _keyboard.Children)
        {
            if (child is ToggleButton toggle)
                toggle.IsChecked = false;
        }
    }

    private void Combo(int[] mods, int key)
    {
        if (_session is null)
            return;
        foreach (var mod in mods)
            _session.KeyScan(mod, true);
        _session.KeyScan(key, true);
        _session.KeyScan(key, false);
        foreach (var mod in mods.Reverse())
            _session.KeyScan(mod, false);
    }
}
