using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using RemoteFlash.App.Services;

namespace RemoteFlash.App.ViewModels;

public sealed partial class MainViewModel : ObservableObject, IDisposable
{
    public static MainViewModel? Current { get; private set; }

    public DevicesViewModel DeviceList { get; }
    public SharingViewModel Sharing { get; }
    public SettingsViewModel Preferences { get; }
    public SessionViewModel RemoteSession { get; }
    public UpdatesViewModel Updates { get; }
    public ProxySettingsViewModel Proxy { get; }
    internal ControlSettings Settings { get; }
    public bool IsAndroid => OperatingSystem.IsAndroid();

    // The desktop sidebar is a 216px menu; phones collapse it to an icon rail
    // so the shared Android layout still leaves a usable page width.
    public double SidebarWidth => IsAndroid ? 72 : 216;
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(IsDevicesTab), nameof(IsShareTab), nameof(IsSettingsTab))]
    private int _selectedTabIndex;

    // Navigation switches pages by index; one bool per page keeps the XAML free
    // of an int converter. Devices is the landing page: connecting to a
    // computer the user already knows is what the app is opened for.
    public bool IsDevicesTab => SelectedTabIndex == 0;
    public bool IsShareTab => SelectedTabIndex == 1;
    public bool IsSettingsTab => SelectedTabIndex == 2;

    // In-app modal sheet. Avalonia's Android lifetime has no separate dialog
    // windows, so every prompt (access password, quick connect, share device,
    // confirm disconnect) is an overlay on the shared view instead of a Window.
    [ObservableProperty] private bool _sheetVisible;
    [ObservableProperty] private bool _sheetIsConnect;
    [ObservableProperty] private bool _sheetIsQuick;
    [ObservableProperty] private bool _sheetIsShare;
    [ObservableProperty] private bool _sheetIsConfirm;
    [ObservableProperty] private bool _sheetIsDanger;
    [ObservableProperty] private string _sheetTitle = "";
    [ObservableProperty] private string _sheetMessage = "";
    [ObservableProperty] private string _sheetTarget = "";
    [ObservableProperty] private string _sheetInput = "";
    [ObservableProperty] private string _sheetError = "";
    [ObservableProperty] private string _sheetPrimaryText = "确认";
    private Func<Task>? _sheetPrimary;
    private AccountDevice? _sheetShareDevice;

    public string AppVersion { get; } =
        typeof(MainViewModel).Assembly.GetName().Version?.ToString(3) ?? "0.0.0";

    public string QuickConnectMessage =>
        "临时连接一台电脑，不保存到设备列表。选择设备 ID（跨网络）或 IP 直连（局域网）。";

    public MainViewModel()
    {
        RemoteSession = new SessionViewModel(this);
        Sharing = new SharingViewModel(this);
        DeviceList = new DevicesViewModel(this);
        Preferences = new SettingsViewModel(this);
        Current = this;
        Settings = ControlSettings.Load();
        Updates = new UpdatesViewModel(Settings, AppVersion);
        Proxy = new ProxySettingsViewModel(Settings, Updates.RefreshProxyRoute, Preferences.RefreshProxyRoute);
        DeviceList.LoadSettings();
        Preferences.LoadSettingsIntoFields();
        Sharing.LocalAddresses = SharingViewModel.GetLocalAddresses();
        DeviceList.ObserveCollections();
        Preferences.RefreshServerState();
        Sharing.StartMonitoring();
    }

    public int CodecCaps
    {
        get => RemoteSession.CodecCaps;
        set => RemoteSession.CodecCaps = value;
    }

    public void SetBackground(bool background) => RemoteSession.SetBackground(background);

    public void NotifyNetworkChanged() => RemoteSession.NotifyNetworkChanged();

    public bool ApplyShareLink(string link)
    {
        const string prefix = "remoteflash://connect?";
        link = link.Trim();
        if (!link.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            return false;

        foreach (var part in link[prefix.Length..].Split('&', StringSplitOptions.RemoveEmptyEntries))
        {
            var pair = part.Split('=', 2);
            if (pair.Length != 2)
                continue;
            var value = Uri.UnescapeDataString(pair[1]);
            switch (pair[0])
            {
            case "host":
                RemoteSession.Host = value;
                break;
            case "port":
                RemoteSession.PortText = value;
                break;
            case "device_id":
                RemoteSession.DeviceId = value;
                break;
            case "relay":
                Preferences.RelayAddress = ControlSettings.NormalizeRelayAddress(value);
                break;
            }
        }

        SelectedTabIndex = 0;
        OpenQuickConnect();
        SheetMessage = "已从分享链接填入连接信息，补充访问密码即可连接。";
        DeviceList.Notice = "已填入分享链接，请补充访问密码";
        return true;
    }

    // ------------------------------------------------------------------
    // In-app sheet
    // ------------------------------------------------------------------

    private void ShowSheet(bool connect, bool quick, bool share, bool confirm)
    {
        SheetIsConnect = connect;
        SheetIsQuick = quick;
        SheetIsShare = share;
        SheetIsConfirm = confirm;
        SheetError = "";
        SheetVisible = true;
    }

    public void StartDeviceMode(DeviceConnectMode mode)
    {
        if (DeviceList.SelectedDevice is not { } entry)
            return;
        // Keep the pane in place while the password prompt is open, so
        // cancelling returns to the same detail instead of a collapsed list.
        OpenConnectSheetFor(entry, mode);
    }

    [RelayCommand]
    private void OpenConnectSheet(DeviceEntry? entry) => OpenConnectSheetFor(entry, DeviceConnectMode.Control);

    private void OpenConnectSheetFor(DeviceEntry? entry, DeviceConnectMode mode)
    {
        if (entry is null)
            return;
        RemoteSession.SetConnectMode(mode);
        DeviceList.SelectedDevice = entry;
        SheetIsDanger = false;
        SheetTitle = entry.Title;
        SheetMessage = mode switch
        {
            DeviceConnectMode.Watch =>
                "输入这台电脑的访问密码。连接成功后只显示画面，不会向主机发送鼠标或键盘输入。",
            DeviceConnectMode.Files =>
                "输入这台电脑的访问密码。连接成功后会自动打开文件选择器，把文件发送到主机。",
            _ => "输入这台电脑的访问密码，密码显示在被控电脑的「共享本机」页。",
        };
        SheetTarget = entry.Subtitle;
        SheetPrimaryText = "连接";
        RemoteSession.Host = entry.Host;
        RemoteSession.PortText = entry.PortText;
        RemoteSession.DeviceId = entry.DeviceId;
        RemoteSession.ConnectByDeviceId = entry.IsDeviceId;
        RemoteSession.Password = DeviceList.CachedPassword(entry.Key) ?? "";
        RemoteSession.ForceRelay = Preferences.RelayEnabled && Settings.ConnectForceRelay;
        _sheetPrimary = ConnectFromSheetAsync;
        ShowSheet(connect: true, quick: false, share: false, confirm: false);
        // Fetch the account ticket while the user is typing the password, so
        // the first connect does not wait for an extra round trip.
        _ = Preferences.PrefetchTicketAsync(entry.DeviceId);
    }

    [RelayCommand]
    private void OpenQuickConnect()
    {
        RemoteSession.SetConnectMode(DeviceConnectMode.Control);
        SheetIsDanger = false;
        SheetTitle = "快速连接";
        SheetMessage = QuickConnectMessage;
        SheetTarget = "";
        SheetPrimaryText = "连接";
        RemoteSession.Password = "";
        RemoteSession.ConnectByDeviceId = Preferences.RelayEnabled && ConnectionTarget.ValidDeviceId(RemoteSession.DeviceId.Trim());
        _sheetPrimary = ConnectFromSheetAsync;
        ShowSheet(connect: false, quick: true, share: false, confirm: false);
    }

    [RelayCommand]
    private void OpenShareSheet(DeviceEntry? entry)
    {
        if (entry?.Account is not { } device)
            return;
        _sheetShareDevice = device;
        SheetIsDanger = false;
        SheetTitle = $"分享 {entry.Title}";
        SheetMessage = "对方用自己的账号登录后，就能在设备列表里看到这台电脑。";
        SheetInput = "";
        SheetPrimaryText = "分享";
        _sheetPrimary = ShareFromSheetAsync;
        ShowSheet(connect: false, quick: false, share: true, confirm: false);
    }

    public void ConfirmDisconnect()
    {
        if (!RemoteSession.InSession)
            return;
        SheetIsDanger = true;
        SheetTitle = "断开连接？";
        SheetMessage = "远控会话将结束并返回设备列表，被控电脑的共享不受影响。";
        SheetPrimaryText = "断开";
        _sheetPrimary = () => RemoteSession.CloseSessionAsync(false);
        ShowSheet(connect: false, quick: false, share: false, confirm: true);
    }

    [RelayCommand]
    private async Task SheetPrimaryAsync()
    {
        if (_sheetPrimary is not { } action)
            return;
        var primary = _sheetPrimary;
        _sheetPrimary = null;
        try
        {
            await primary();
        }
        finally
        {
            // 校验失败时浮层留在原地，恢复处理器，修正输入后才能再次提交。
            if (SheetVisible && _sheetPrimary is null)
                _sheetPrimary = primary;
        }
    }

    [RelayCommand]
    private void SheetCancel()
    {
        _sheetPrimary = null;
        RemoteSession.ResetConnectMode();
        SheetVisible = false;
    }

    internal void DismissDisconnectConfirmation()
    {
        if (!SheetIsConfirm)
            return;
        _sheetPrimary = null;
        SheetVisible = false;
    }

    private async Task ConnectFromSheetAsync()
    {
        if (RemoteSession.Host.Trim().Length == 0 && (!Preferences.RelayEnabled || RemoteSession.DeviceId.Trim().Length == 0))
        {
            SheetError = Preferences.RelayEnabled ? "请输入设备 ID 或主机地址" : "请输入主机地址";
            return;
        }
        if (!int.TryParse(RemoteSession.PortText, out var port) || port is < 1 or > 65535)
        {
            SheetError = "端口必须在 1–65535 之间";
            return;
        }
        if (RemoteSession.Password.Length is < 4 or > 32)
        {
            SheetError = "访问密码需为 4–32 个字符";
            return;
        }
        SheetVisible = false;
        DeviceList.Notice = "";
        RemoteSession.Error = "";
        await RemoteSession.ConnectAsync();
    }

    private async Task ShareFromSheetAsync()
    {
        var email = SheetInput.Trim();
        if (email.Length == 0 || !email.Contains('@'))
        {
            SheetError = "请输入对方账号邮箱";
            return;
        }
        SheetVisible = false;
        if (_sheetShareDevice is { } device)
            await Preferences.ShareAccountDeviceAsync(device, email, "control");
    }

    // Automation/CI hook: the desktop head can prefill and connect without
    // driving the UI. Unset variables keep the interactive defaults.
    public bool ApplyEnvironment()
    {
        // Appearance override for screenshots and smoke tests; not persisted.
        var appearance = Environment.GetEnvironmentVariable("REMOTEFLASH_APPEARANCE");
        if (!string.IsNullOrEmpty(appearance))
            SettingsViewModel.ApplyAppearance(appearance.ToLowerInvariant() switch
            {
                "light" => 1,
                "dark" => 2,
                _ => 0,
            });
        var permanent = Environment.GetEnvironmentVariable("REMOTEFLASH_PERMANENT_PASSWORD");
        if (!string.IsNullOrEmpty(permanent))
            Sharing.PermanentPassword = permanent;
        var host = Environment.GetEnvironmentVariable("REMOTEFLASH_HOST");
        var port = Environment.GetEnvironmentVariable("REMOTEFLASH_PORT");
        var password = Environment.GetEnvironmentVariable("REMOTEFLASH_PASSWORD");
        var id = Environment.GetEnvironmentVariable("REMOTEFLASH_DEVICE_ID");
        var relay = Environment.GetEnvironmentVariable("REMOTEFLASH_RELAY");
        var relayKey = Environment.GetEnvironmentVariable("REMOTEFLASH_RELAY_KEY");
        var accountEmail = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCOUNT_EMAIL");
        var accountPassword = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCOUNT_PASSWORD");
        if (string.IsNullOrEmpty(host) && string.IsNullOrEmpty(id))
            return false;
        if (!string.IsNullOrEmpty(host))
            RemoteSession.Host = host;
        if (!string.IsNullOrEmpty(port) && int.TryParse(port, out _))
            RemoteSession.PortText = port;
        if (!string.IsNullOrEmpty(password))
            RemoteSession.Password = password;
        if (!string.IsNullOrEmpty(id))
        {
            RemoteSession.DeviceId = id;
            RemoteSession.ConnectByDeviceId = true;
        }
        if (!string.IsNullOrEmpty(relay))
            Preferences.RelayAddress = ControlSettings.NormalizeRelayAddress(relay);
        if (!string.IsNullOrEmpty(relayKey))
            Preferences.RelayKey = relayKey;
        if (!string.IsNullOrEmpty(accountEmail))
            Preferences.AccountEmail = accountEmail;
        if (!string.IsNullOrEmpty(accountPassword))
            Preferences.AccountPassword = accountPassword;
        RemoteSession.AutoAcceptFingerprint = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCEPT_FINGERPRINT") == "1";
        return !string.IsNullOrEmpty(password);
    }

    public void Dispose()
    {
        Updates.Dispose();
        RemoteSession.StopPolling();
        Preferences.StopAccountRefresh();
        Sharing.Dispose();
        RemoteSession.Session.Dispose();
        Preferences.SaveSettings();
        if (ReferenceEquals(Current, this))
            Current = null;
    }
}
