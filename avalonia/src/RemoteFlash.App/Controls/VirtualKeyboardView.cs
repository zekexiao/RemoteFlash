using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using RemoteFlash.Native;

namespace RemoteFlash.App.Controls;

// On-screen PC keyboard for Android. Scan codes are Set-1; extended keys carry
// 0xE0 in the high byte, matching the host injector. Modifiers are sticky:
// arming Ctrl and then tapping C sends Ctrl+C once and disarms.
//
// The keys share one column grid instead of flowing into a WrapPanel, so every
// row is fixed the way a physical keyboard is: QWERTY always keeps its ten
// keys and never spills into an extra row when the phone is narrow. Keys take
// a whole number of the grid's half-units, so they stretch with the available
// width while wider keys (Tab, Shift, Space) stay wider than letters.
//
// The function row is the exception: Esc and Del are pinned to the edges and
// the F-keys plus the arrow cluster scroll horizontally between them. Those
// arrow keys are what keeps the bottom letter row on its standard stagger.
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
    private const int ScanCapsLock = 0x3A;
    private const int ScanWin = 0xE05B;
    private const int ScanLeft = 0xE04B;
    private const int ScanUp = 0xE048;
    private const int ScanRight = 0xE04D;
    private const int ScanDown = 0xE050;
    private const int ScanDelete = 0xE053;

    // Column grid shared by every row. A letter key is two half-units wide, so
    // the grid is 26 half-units; every row adds up to the same 13 full units
    // and the rows stay aligned like a physical keyboard. Half-units let the
    // side keys (Tab, Caps, Enter, Shift) be wider without wasting a full unit.
    private const int Columns = 26;
    private const double UnitColumns = Columns / 2.0;
    private const double KeyMargin = 1.5;
    private const double MinKeyHeight = 24;
    private const double MaxKeyHeight = 42;
    private const int KeyRows = 6;
    // The panel shares the page with the picture; on a landscape phone the
    // rows may only take less than half the window before the video gets
    // unusable.
    private const double MaxHeightShare = 0.45;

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
    private readonly List<Button> _keyButtons = [];
    private readonly List<(Button Button, double Units)> _stripKeys = [];
    private readonly StackPanel _functionKeys = new() { Orientation = Orientation.Horizontal };
    private readonly ScrollViewer _functionStrip = new()
    {
        HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden,
        VerticalScrollBarVisibility = ScrollBarVisibility.Disabled,
        Padding = new Thickness(0),
        BorderThickness = new Thickness(0),
    };
    private readonly Grid _keyboard = new() { RowDefinitions = new("Auto,Auto,Auto,Auto,Auto,Auto") };
    private readonly WrapPanel _shortcutPanel = new() { Orientation = Orientation.Horizontal };
    private readonly Grid _root = new() { RowDefinitions = new("Auto,Auto"), RowSpacing = 4 };
    private SessionController? _session;
    private double _keyHeight = 34;
    private double _keyWidth;

    public VirtualKeyboardView()
    {
        for (var i = 0; i < Columns; i++)
            _keyboard.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });

        _functionStrip.Content = _functionKeys;
        Content = _root;
        _root.Children.Add(_keyboard);
        _root.Children.Add(_shortcutPanel);
        Grid.SetRow(_shortcutPanel, 1);
        BuildKeyboard();
        BuildShortcuts();
        _shortcutPanel.IsVisible = false;
        _keyboard.SizeChanged += (_, _) => UpdateKeySizes();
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

    private void Add(Control control, int row, int column, int span)
    {
        Grid.SetRow(control, row);
        Grid.SetColumn(control, column);
        Grid.SetColumnSpan(control, span);
        _keyboard.Children.Add(control);
    }

    private Button CreateButton(string label)
    {
        var button = new Button
        {
            Content = label,
            Margin = new Thickness(KeyMargin),
            Padding = new Thickness(0),
            MinHeight = 0,
            FontSize = 12,
            HorizontalAlignment = HorizontalAlignment.Stretch,
            VerticalAlignment = VerticalAlignment.Stretch,
            HorizontalContentAlignment = HorizontalAlignment.Center,
            VerticalContentAlignment = VerticalAlignment.Center,
        };
        button.Height = _keyHeight;
        _keyButtons.Add(button);
        return button;
    }

    private void Key(string label, int scan, int row, int column, int span = 1)
    {
        var button = CreateButton(label);
        button.Click += (_, _) => Tap(scan);
        Add(button, row, column, span);
    }

    // Keys inside the scrolling function strip: they are not placed on the
    // column grid, so their width is kept in unit multiples and refreshed with
    // the rest of the keyboard.
    private void FunctionKey(string label, int scan, double units)
    {
        var button = CreateButton(label);
        button.Width = units * 26;
        button.Click += (_, _) => Tap(scan);
        _functionKeys.Children.Add(button);
        _stripKeys.Add((button, units));
    }

    private void Modifier(string label, int scan, int row, int column, int span = 1)
    {
        var button = new ToggleButton
        {
            Content = label,
            Margin = new Thickness(KeyMargin),
            Padding = new Thickness(0),
            MinHeight = 0,
            FontSize = 12,
            HorizontalAlignment = HorizontalAlignment.Stretch,
            VerticalAlignment = VerticalAlignment.Stretch,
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
        button.Height = _keyHeight;
        _keyButtons.Add(button);
        Add(button, row, column, span);
    }

    private void BuildKeyboard()
    {
        // Function row: Esc and Del stay pinned to the edges. The F-keys and
        // the arrow cluster live in a strip between them and scroll sideways,
        // so a narrow phone can still reach all of them.
        Key("Esc", ScanEsc, 0, 0, 4);
        Add(_functionStrip, 0, 4, 16);
        Key("Del", ScanDelete, 0, 20, 6);
        FunctionKey("F1", 0x3B, 1.75);
        FunctionKey("F2", 0x3C, 1.75);
        FunctionKey("F3", 0x3D, 1.75);
        FunctionKey("F4", 0x3E, 1.75);
        FunctionKey("←", ScanLeft, 1.5);
        FunctionKey("↑", ScanUp, 1.5);
        FunctionKey("↓", ScanDown, 1.5);
        FunctionKey("→", ScanRight, 1.5);

        // Number row: Tab + ten digits + Backspace = 13 units.
        Key("Tab", ScanTab, 1, 0, 3);
        var digitColumn = 3;
        foreach (var ch in "1234567890")
        {
            Key(ch.ToString(), ch == '0' ? 0x0B : ch - '0' + 1, 1, digitColumn, 2);
            digitColumn += 2;
        }
        Key("⌫", ScanBackspace, 1, 23, 3);

        // QWERTY row: Caps + ten keys + Enter = 13 units.
        Key("Caps", ScanCapsLock, 2, 0, 3);
        var qwertyColumn = 3;
        foreach (var ch in "qwertyuiop")
        {
            Key(ch.ToString(), Letters[ch], 2, qwertyColumn, 2);
            qwertyColumn += 2;
        }
        Key("⏎", ScanEnter, 2, 23, 3);

        // Home row: Shift + nine keys + a second Enter = 13 units.
        Modifier("Shift", ScanShift, 3, 0, 4);
        var homeColumn = 4;
        foreach (var ch in "asdfghjkl")
        {
            Key(ch.ToString(), Letters[ch], 3, homeColumn, 2);
            homeColumn += 2;
        }
        Key("⏎", ScanEnter, 3, 22, 4);

        // Bottom letter row: standard stagger — Shift, then zxcvbnm starting
        // under the a/s gap, with a thumb-side Backspace on the right.
        Modifier("Shift", ScanShift, 4, 0, 5);
        var bottomColumn = 5;
        foreach (var ch in "zxcvbnm")
        {
            Key(ch.ToString(), Letters[ch], 4, bottomColumn, 2);
            bottomColumn += 2;
        }
        Key("⌫", ScanBackspace, 4, 19, 7);

        // Modifier row: Ctrl, Alt, Win and a wide Space = 13 units.
        Modifier("Ctrl", ScanCtrl, 5, 0, 4);
        Modifier("Alt", ScanAlt, 5, 4, 4);
        Modifier("Win", ScanWin, 5, 8, 4);
        Key("Space", ScanSpace, 5, 12, 14);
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

    // The keyboard stretches to the panel width, so the key height follows the
    // column width: narrow phones keep every row inside the screen, wide
    // tablets do not end up with paper-thin keys. A landscape window caps the
    // height as well so the rows never crowd out the picture.
    private void UpdateKeySizes()
    {
        var width = _keyboard.Bounds.Width;
        if (width <= 0)
            return;
        var maxHeight = MaxKeyHeight;
        if (TopLevel.GetTopLevel(this) is { } top && top.ClientSize.Height > 0)
            maxHeight = Math.Min(maxHeight, top.ClientSize.Height * MaxHeightShare / KeyRows);
        var height = Math.Round(Math.Clamp(width / UnitColumns * 1.3, Math.Min(MinKeyHeight, maxHeight), maxHeight));
        if (Math.Abs(height - _keyHeight) < 0.5 && Math.Abs(width - _keyWidth) < 0.5)
            return;
        _keyHeight = height;
        _keyWidth = width;
        var fontSize = Math.Clamp(height * 0.34, 10, 15);
        foreach (var button in _keyButtons)
        {
            button.Height = height;
            button.FontSize = fontSize;
        }
        var unitWidth = width / UnitColumns;
        foreach (var (button, units) in _stripKeys)
            button.Width = Math.Max(1, units * unitWidth - 2 * KeyMargin);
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
