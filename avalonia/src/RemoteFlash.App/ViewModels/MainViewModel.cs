using System.Collections.ObjectModel;
using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using Avalonia;
using Avalonia.Media.Imaging;
using Avalonia.Styling;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using QRCoder;
using RemoteFlash.App.Services;
using RemoteFlash.Native;

namespace RemoteFlash.App.ViewModels;

// One shared control center and one active client session. The control center
// owns the host process, persisted settings/devices and the connect form; a
// successful connect switches the window to the session page without stopping
// a running share.
public partial class MainViewModel : ObservableObject, IDisposable
{
    public static MainViewModel? Current { get; private set; }

    private readonly DispatcherTimer _stateTimer;
    private readonly DispatcherTimer _statsTimer;
    private readonly DispatcherTimer _cursorTimer;
    private readonly DispatcherTimer _accountTimer;
    private readonly List<string> _logLines = [];
    private readonly object _logLock = new();
    private DateTime _deadline = DateTime.MaxValue;
    private DateTime _connectStartedUtc;
    // Reconnect state. A live session that loses its path keeps running in the
    // native layer and re-rendezvouses on its own; only when that does not
    // recover do we restart the session (which also re-resolves DNS and
    // reloads the account ticket).
    private static readonly TimeSpan NativeRecoveryWindow = TimeSpan.FromSeconds(15);
    private static readonly TimeSpan RestartWindow = TimeSpan.FromSeconds(10);
    private const int InitialRetryLimit = 3;
    private DateTime _dropDetectedUtc = DateTime.MinValue;
    private DateTime _nextRestartUtc = DateTime.MaxValue;
    private int _reconnectAttempts;
    private bool _restartInFlight;
    private bool _everConnected;
    private bool _connected;
    private bool _closing;
    private string? _autoAcceptedFingerprint;
    private bool _inputSelfTestStarted;
    private ConnectionProfile? _activeProfile;
    private string _accountToken = "";
    private byte[]? _cachedTicket;
    private string _cachedTicketDevice = "";
    private long _cachedTicketExpiresAt;
    private bool _accountTicketInUse;
    private string _accountDeviceId = "";
    private string _accountDeviceRefreshToken = "";
    private long _accountDeviceCertExpiresAt;
    private DeviceConnectMode _pendingConnectMode = DeviceConnectMode.Control;
    private bool _pendingFileTransfer;

    public SessionController Session { get; } = new();

    // Raised once a file-transfer connect reaches the host; the session page
    // owns the platform file picker, so the view model only asks for it.
    public event Action? SendFileRequested;
    public HostManager Hosting { get; } = new();
    public ControlSettings Settings { get; }
    public ObservableCollection<ManagedDevice> Devices { get; } = [];
    public ObservableCollection<RecentConnection> Recents { get; } = [];
    public ObservableCollection<AccountDevice> AccountDevices { get; } = [];

    public IReadOnlyList<string> QualityOptions { get; } = ["省流", "均衡", "原画", "精细", "极速"];
    public bool CanShareHost => OperatingSystem.IsWindows();
    public bool CanSendFile => true;
    public bool IsAndroid => OperatingSystem.IsAndroid();

    // The desktop sidebar is a 216px menu; phones collapse it to an icon rail
    // so the shared Android layout still leaves a usable page width.
    public double SidebarWidth => IsAndroid ? 72 : 216;
    public bool ShowHostRegistration => CanShareHost && RelayEnabled && AccountSignedIn;

    // Test-only: accept the first-contact fingerprint without a human.
    public bool AutoAcceptFingerprint { get; private set; }

    // Desktop decoders handle H.264, HEVC and 4:4:4. Android overrides this with
    // the MediaCodec capability mask before connecting.
    public int CodecCaps { get; set; } = 7;

    [ObservableProperty] private string _host = "127.0.0.1";
    [ObservableProperty] private string _portText = "47800";
    [ObservableProperty] private string _password = "";
    [ObservableProperty] private string _masterAddress = "";
    [ObservableProperty] private string _masterKey = "";
    [ObservableProperty] private string _masterRegistrationInput = "";
    [ObservableProperty] private string _masterRegistrationStatus = "";
    [ObservableProperty] private string _deviceId = "";
    [ObservableProperty] private bool _forceRelay;
    [ObservableProperty] private bool _inSession;
    [ObservableProperty] private bool _isBusy;
    [ObservableProperty] private string _status = "未连接";
    [ObservableProperty] private string _error = "";
    [ObservableProperty] private string _statsText = "";
    [ObservableProperty] private string _fileProgressText = "";
    [ObservableProperty] private string _targetText = "";
    [ObservableProperty] private bool _promptVisible;
    [ObservableProperty] private string _promptTarget = "";
    [ObservableProperty] private string _promptFingerprint = "";
    [ObservableProperty] private int _selectedTabIndex;

    // Navigation switches pages by index; one bool per page keeps the XAML free
    // of an int converter. Devices is the landing page: connecting to a
    // computer the user already knows is what the app is opened for.
    public bool IsDevicesTab => SelectedTabIndex == 0;
    public bool IsShareTab => SelectedTabIndex == 1;
    public bool IsSettingsTab => SelectedTabIndex == 2;

    partial void OnSelectedTabIndexChanged(int value)
    {
        OnPropertyChanged(nameof(IsDevicesTab));
        OnPropertyChanged(nameof(IsShareTab));
        OnPropertyChanged(nameof(IsSettingsTab));
    }

    // Appearance: follow the system, or pin one variant. The app re-skins itself
    // from the theme dictionaries in App.axaml, so this only flips
    // Application.RequestedThemeVariant.
    public IReadOnlyList<string> AppearanceOptions { get; } = ["跟随系统", "浅色", "深色"];
    [ObservableProperty] private int _selectedAppearance;

    public bool IsAppearanceSystem => SelectedAppearance == 0;
    public bool IsAppearanceLight => SelectedAppearance == 1;
    public bool IsAppearanceDark => SelectedAppearance == 2;

    partial void OnSelectedAppearanceChanged(int value)
    {
        var clamped = Math.Clamp(value, 0, 2);
        Settings.Appearance = clamped;
        Settings.Save();
        ApplyAppearance(clamped);
        OnPropertyChanged(nameof(IsAppearanceSystem));
        OnPropertyChanged(nameof(IsAppearanceLight));
        OnPropertyChanged(nameof(IsAppearanceDark));
    }

    private static void ApplyAppearance(int value)
    {
        if (Application.Current is not { } app)
            return;
        app.RequestedThemeVariant = value switch
        {
            1 => ThemeVariant.Light,
            2 => ThemeVariant.Dark,
            _ => ThemeVariant.Default,
        };
    }

    // Session presentation and quality.
    [ObservableProperty] private int _selectedQuality = 1;
    [ObservableProperty] private int _videoWidth;
    [ObservableProperty] private int _videoHeight;
    [ObservableProperty] private double _videoAspect = 16.0 / 9.0;
    [ObservableProperty] private double _cursorX = 0.5;
    [ObservableProperty] private double _cursorY = 0.5;
    [ObservableProperty] private bool _cursorVisible;
    [ObservableProperty] private int _cursorShape;

    // Watch mode keeps the media session but drops every input path, so the
    // user can observe a machine without taking its mouse or keyboard.
    [ObservableProperty] private bool _watchMode;

    public bool ShowMobileToolbar => IsAndroid && !WatchMode;

    partial void OnWatchModeChanged(bool value)
    {
        OnPropertyChanged(nameof(ShowMobileToolbar));
        if (!value)
            return;
        Session.ReleaseAll();
        Session.SetKeyboardCapture(false);
    }

    // Account control plane.
    [ObservableProperty] private string _accountEmail = "";
    [ObservableProperty] private string _accountPassword = "";
    [ObservableProperty] private string _accountStatus = "";
    [ObservableProperty] private string _accountPlan = "";
    [ObservableProperty] private bool _accountBusy;
    [ObservableProperty] private bool _accountSignedIn;
    [ObservableProperty] private bool _rememberPasswords = true;
    [ObservableProperty] private string _accountHostName = Environment.MachineName;
    [ObservableProperty] private string _accountHostRegistrationText = "本机尚未注册到账号";
    [ObservableProperty] private bool _accountHostBusy;

    // Host/share state.
    [ObservableProperty] private bool _shareRunning;
    [ObservableProperty] private string _sharePassword = "";
    [ObservableProperty] private string _hostDeviceId = "";
    [ObservableProperty] private string _hostFingerprint = "";
    [ObservableProperty] private string _hostStatus = "";
    [ObservableProperty] private string _hostLog = "";
    [ObservableProperty] private string _shareError = "";
    [ObservableProperty] private int _relayState;
    [ObservableProperty] private string _localAddresses = "";
    [ObservableProperty] private string _shareLink = "";
    [ObservableProperty] private Bitmap? _shareQr;
    [ObservableProperty] private string _relayProbeText = "";
    [ObservableProperty] private bool _relayProbeBusy;

    // Host configuration. Port and monitor stay on the sharing side; the media
    // requirement (bitrate, fps, codec, chroma) belongs to each connected
    // client and is sent over SessionConfig, so it is not a host setting.
    [ObservableProperty] private string _hostPortText = "47800";
    [ObservableProperty] private string _hostMonitorText = "0";
    [ObservableProperty] private bool _hostAdaptive = true;
    [ObservableProperty] private bool _hostForceRelay;
    [ObservableProperty] private bool _tempPasswordDaily;
    [ObservableProperty] private string _permanentPassword = "";

    // Device editor. The target is either a 9-digit device ID or a LAN address
    // (host + port); the port field is ignored for device IDs.
    [ObservableProperty] private string _newDeviceId = "";
    [ObservableProperty] private string _newDevicePort = "47800";
    [ObservableProperty] private string _newDeviceName = "";
    [ObservableProperty] private string _newDeviceGroup = "";

    // Unified device list (account devices, saved devices and recents) with a
    // text filter. DeviceEntries is the filtered view the page binds to.
    [ObservableProperty] private string _deviceFilter = "";
    [ObservableProperty] private string _deviceError = "";
    [ObservableProperty] private bool _addPanelOpen;
    [ObservableProperty] private bool _sessionConnected;
    [ObservableProperty] private string _notice = "";
    [ObservableProperty] private DeviceEntry? _selectedDevice;
    [ObservableProperty] private bool _deviceDetailOpen;
    private int _deviceCount;

    // The detail pane is a fixed second column on desktop and nearly the whole
    // page on phones, where the list has no room to stay visible beside it.
    public double DeviceDetailWidth => IsAndroid ? 340 : 400;

    public ObservableCollection<DeviceEntry> DeviceEntries { get; } = [];

    public bool HasDevices => DeviceEntries.Count > 0;
    public bool HasAnyDevices => _deviceCount > 0;
    public bool NoMatches => _deviceCount > 0 && DeviceEntries.Count == 0;
    public string DeviceCountText => _deviceCount == 0 ? "" : _deviceCount.ToString(CultureInfo.InvariantCulture);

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

    public string ShareAddress =>
        string.IsNullOrEmpty(LocalAddresses) ? "本机地址未知" : LocalAddresses;

    // MasterAddress is the only relay setting. Device-ID connections use it for
    // discovery, and the account control plane is served by the same master, so
    // AccountServer is derived instead of stored (loopback dev uses the admin
    // port from docker-compose, everything else goes through HTTPS on 443).
    public string Relay => ControlSettings.NormalizeMasterAddress(MasterAddress);

    public string AccountServer
    {
        get
        {
            var relay = Relay;
            if (relay.Length == 0 || !TryParseEndpoint(relay, out var host, out _))
                return "";
            var authority = host.Contains(':') ? $"[{host}]" : host;
            return host is "127.0.0.1" or "::1" or "localhost"
                ? $"http://{authority}:8081"
                : $"https://{authority}";
        }
    }

    public string AccountServerDisplay =>
        AccountServer.Length == 0 ? "未设置中继地址，账号服务地址会从它推导" : $"账号服务：{AccountServer}";

    public string RelayDisplay => Relay.Length == 0
        ? "尚未设置中继地址（在「设置 → 连接方式」里填写），目前只能在局域网内按 IP 直连"
        : $"经由 {Relay}";

    // A relay (master) is what makes device IDs and the account control plane
    // reachable. Without a valid address the app is a LAN-only direct
    // connection client, so the account and ID surfaces stay hidden instead of
    // offering actions that cannot work.
    public bool RelayEnabled =>
        Relay.Length > 0 && MasterRegistrationLink.Format(Relay, "").Length > 0;
    public bool ShowAccountSection => RelayEnabled;
    public bool ShowAccountDevices => RelayEnabled && AccountSignedIn;
    public bool ShowForceRelay => CanShareHost && RelayEnabled;

    public string SettingsSubtitle => RelayEnabled
        ? "账号、连接方式和这台电脑的共享参数。"
        : "连接方式和这台电脑的共享参数。未配置中继时只能按 IP 直连。";

    public string AddDeviceHelp => RelayEnabled
        ? "填被控电脑「共享本机」页显示的 9 位设备 ID（跨网络），或局域网主机地址加端口。"
        : "填被控电脑的局域网主机地址加端口。9 位设备 ID 跨网络连接需要先在「设置 → 连接方式」配置中继。";

    public string NewDevicePlaceholder => RelayEnabled ? "123456789 或 192.168.1.20" : "192.168.1.20";

    public string NewDeviceLabel => RelayEnabled ? "设备 ID 或主机地址" : "主机地址";

    public string DevicesEmptyHelp => RelayEnabled
        ? "添加一台被控电脑（设备 ID 或局域网地址），或者直接连一次，之后它会出现在这里。"
        : "添加一台局域网内的被控电脑（主机地址加端口），或者直接连一次，之后它会出现在这里。";

    public string DeviceFilterPlaceholder => RelayEnabled
        ? "搜索名称、设备 ID、地址或分组"
        : "搜索名称、地址或分组";

    public string QuickConnectMessage => RelayEnabled
        ? "临时连接一台电脑，不保存到设备列表。跨网络填设备 ID，局域网填主机地址。"
        : "临时连接一台电脑，不保存到设备列表。填写局域网主机地址。";

    // Password and device ID share one row on the share page; with no relay
    // the device ID card disappears and the password card takes the row.
    public int ShareInfoColumnSpan => RelayEnabled ? 1 : 3;

    partial void OnMasterAddressChanged(string value)
    {
        OnPropertyChanged(nameof(Relay));
        OnPropertyChanged(nameof(AccountServer));
        OnPropertyChanged(nameof(AccountServerDisplay));
        OnPropertyChanged(nameof(RelayDisplay));
        OnPropertyChanged(nameof(RelayEnabled));
        OnPropertyChanged(nameof(ShowAccountSection));
        OnPropertyChanged(nameof(ShowAccountDevices));
        OnPropertyChanged(nameof(ShowForceRelay));
        OnPropertyChanged(nameof(SettingsSubtitle));
        OnPropertyChanged(nameof(AddDeviceHelp));
        OnPropertyChanged(nameof(NewDevicePlaceholder));
        OnPropertyChanged(nameof(NewDeviceLabel));
        OnPropertyChanged(nameof(DevicesEmptyHelp));
        OnPropertyChanged(nameof(DeviceFilterPlaceholder));
        OnPropertyChanged(nameof(QuickConnectMessage));
        OnPropertyChanged(nameof(ShareInfoColumnSpan));
        // Rows that need a device ID (account devices, saved IDs, ID recents)
        // are filtered out while the relay is off.
        RefreshDeviceEntries();
        // A share link built before the relay was removed may embed a device
        // ID that can no longer be resolved.
        if (!RelayEnabled && ShareLink.Length > 0)
        {
            ShareLink = "";
            ShareQr?.Dispose();
            ShareQr = null;
        }
    }

    // Pasting a registration string fills the address/key fields immediately.
    // It deliberately does not save or probe; the user still confirms through
    // the normal save path (login, connect or starting a share).
    partial void OnMasterRegistrationInputChanged(string value)
    {
        var text = value.Trim();
        // A bare hostname is also a valid address, but auto-applying every
        // keystroke while the user types one would keep overwriting the saved
        // address. Only fill automatically for a complete-looking string.
        var complete = text.StartsWith(MasterRegistrationLink.UriPrefix, StringComparison.OrdinalIgnoreCase) ||
                       text.Contains('#') ||
                       text.Contains(':');
        if (complete && MasterRegistrationLink.TryParse(text, out _, out _))
            ApplyMasterRegistration(text, report: false);
    }

    public string GetMasterRegistrationLink() =>
        MasterRegistrationLink.Format(Relay, MasterKey.Trim());

    public bool ApplyMasterRegistration(string text, bool report = true)
    {
        if (!MasterRegistrationLink.TryParse(text, out var registration, out var error))
        {
            if (report)
                MasterRegistrationStatus = error;
            return false;
        }

        MasterAddress = registration.Address;
        MasterKey = registration.Key;
        MasterRegistrationStatus = registration.Key.Length == 0
            ? $"已填入 Master 地址 {registration.Address}"
            : $"已填入 {registration.Address} 和访问密钥";
        return true;
    }

    [RelayCommand]
    private void ImportMasterRegistration()
    {
        if (string.IsNullOrWhiteSpace(MasterRegistrationInput))
        {
            MasterRegistrationStatus = "请先粘贴 Master 注册串";
            return;
        }
        ApplyMasterRegistration(MasterRegistrationInput);
    }

    public MainViewModel()
    {
        Current = this;
        Settings = ControlSettings.Load();
        foreach (var device in Settings.Devices)
            Devices.Add(device);
        foreach (var recent in Settings.Recents)
            Recents.Add(recent);
        LoadSettingsIntoFields();
        LocalAddresses = GetLocalAddresses();
        Devices.CollectionChanged += (_, _) => RefreshDeviceEntries();
        Recents.CollectionChanged += (_, _) => RefreshDeviceEntries();
        AccountDevices.CollectionChanged += (_, _) => RefreshDeviceEntries();
        RefreshDeviceEntries();

        HostStatus = Hosting.Available
            ? HostManager.ServiceInstalled
                ? HostManager.ServiceRunning ? "后台服务已就绪" : "后台服务已安装（未运行）"
                : "后台未运行"
            : "未找到 remoteflash_host.exe（请与界面一起发布）";
        Hosting.HostEvent += OnHostEvent;
        Hosting.LogReceived += OnHostLog;
        Hosting.RunningChanged += running => Dispatcher.UIThread.Post(() =>
        {
            ShareRunning = running;
            if (!running)
            {
                SharePassword = "";
                RelayState = 0;
            }
        });

        _stateTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(200) };
        _stateTimer.Tick += (_, _) => PollState();
        _statsTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        _statsTimer.Tick += (_, _) => PollStats();
        _cursorTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(50) };
        _cursorTimer.Tick += (_, _) => PollCursor();
        _accountTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(15) };
        _accountTimer.Tick += async (_, _) => await RefreshAccountTicketAsync(notify: true);
    }

    private void LoadSettingsIntoFields()
    {
        HostPortText = Settings.HostPort.ToString(CultureInfo.InvariantCulture);
        HostMonitorText = Settings.Monitor.ToString(CultureInfo.InvariantCulture);
        HostAdaptive = Settings.Adaptive;
        MasterAddress = Settings.MasterAddress;
        MasterKey = SecretStore.Unprotect(Settings.MasterKeyBlob) ?? "";
        HostForceRelay = Settings.ForceRelay;
        TempPasswordDaily = Settings.TempPasswordMode == 1;
        Host = Settings.ConnectHost;
        PortText = Settings.ConnectPort;
        DeviceId = Settings.ConnectDeviceId;
        ForceRelay = Settings.ConnectForceRelay;
        RememberPasswords = Settings.RememberPasswords;
        SelectedQuality = Math.Clamp(Settings.DefaultQuality, 0, QualityOptions.Count - 1);
        SelectedAppearance = Math.Clamp(Settings.Appearance, 0, AppearanceOptions.Count - 1);

        AccountEmail = Settings.AccountEmail;
        AccountPlan = Settings.AccountPlan;
        _accountToken = SecretStore.Unprotect(Settings.AccountTokenBlob) ?? "";
        AccountSignedIn = _accountToken.Length > 0;
        var ticketText = SecretStore.Unprotect(Settings.AccountTicketBlob);
        if (!string.IsNullOrEmpty(ticketText))
        {
            try
            {
                _cachedTicket = Convert.FromBase64String(ticketText);
            }
            catch (FormatException)
            {
                _cachedTicket = null;
            }
        }
        _cachedTicketDevice = Settings.AccountTicketDevice;
        _cachedTicketExpiresAt = Settings.AccountTicketExpiresAt;
        _accountDeviceId = Settings.AccountDeviceId;
        _accountDeviceRefreshToken = SecretStore.Unprotect(Settings.AccountDeviceRefreshBlob) ?? "";
        _accountDeviceCertExpiresAt = Settings.AccountDeviceCertExpiresAt;
        AccountHostName = string.IsNullOrWhiteSpace(Settings.AccountHostName)
            ? Environment.MachineName
            : Settings.AccountHostName;
        UpdateAccountHostRegistrationText();
        if (AccountSignedIn)
            AccountStatus = $"已登录 {AccountEmail}" + (AccountPlan.Length > 0 ? $" · {AccountPlan}" : "");
    }

    private static string ProtectSetting(string plaintext, string existingBlob)
    {
        if (string.IsNullOrEmpty(plaintext))
            return "";
        return SecretStore.Protect(plaintext) ?? existingBlob;
    }

    private void SaveSettings()
    {
        if (int.TryParse(HostPortText, out var port))
            Settings.HostPort = port;
        if (int.TryParse(HostMonitorText, out var monitor))
            Settings.Monitor = monitor;
        Settings.Adaptive = HostAdaptive;
        Settings.MasterAddress = MasterAddress.Trim();
        if (SecretStore.Available)
            Settings.MasterKeyBlob = ProtectSetting(MasterKey.Trim(), Settings.MasterKeyBlob);
        Settings.ForceRelay = HostForceRelay;
        Settings.TempPasswordMode = TempPasswordDaily ? 1 : 0;
        Settings.ConnectHost = Host;
        Settings.ConnectPort = PortText;
        Settings.ConnectDeviceId = DeviceId;
        Settings.ConnectForceRelay = ForceRelay;
        Settings.RememberPasswords = RememberPasswords;
        Settings.DefaultQuality = SelectedQuality;

        Settings.AccountEmail = AccountEmail.Trim();
        Settings.AccountPlan = AccountPlan;
        // Without a protector the in-memory secrets cannot be re-encrypted, and
        // writing "" would destroy the still-valid ciphertext on disk. An empty
        // plaintext still clears its blob (logout, revoked account).
        if (SecretStore.Available)
        {
            Settings.AccountTokenBlob = ProtectSetting(_accountToken, Settings.AccountTokenBlob);
            if (_cachedTicket is { Length: > 0 })
            {
                // Keep the ticket blob and its metadata as one consistent
                // snapshot. If encryption fails, preserving the old blob but
                // writing the new device/expiry would make the next launch use
                // that old ticket for the wrong device.
                var ticketBlob = SecretStore.Protect(Convert.ToBase64String(_cachedTicket));
                if (ticketBlob is not null)
                {
                    Settings.AccountTicketBlob = ticketBlob;
                    Settings.AccountTicketDevice = _cachedTicketDevice;
                    Settings.AccountTicketExpiresAt = _cachedTicketExpiresAt;
                }
            }
            else
            {
                Settings.AccountTicketBlob = "";
                Settings.AccountTicketDevice = "";
                Settings.AccountTicketExpiresAt = 0;
            }
        }
        Settings.AccountDeviceId = _accountDeviceId;
        if (SecretStore.Available)
            Settings.AccountDeviceRefreshBlob = ProtectSetting(_accountDeviceRefreshToken, Settings.AccountDeviceRefreshBlob);
        Settings.AccountDeviceCertExpiresAt = _accountDeviceCertExpiresAt;
        Settings.AccountHostName = AccountHostName.Trim();

        Settings.Devices = Devices.ToList();
        Settings.Recents = Recents.ToList();
        Settings.Save();
    }

    // Bitrate, fps, codec and chroma are client requirements: 0 / -1 mean "no
    // requirement" and the host resolves them against its hardware. 极速 uses
    // gray chroma so the encoder spends almost nothing on color.
    private static readonly (int BitrateMbps, int Fps, int Codec, int Chroma)[] QualityPresets =
        [(2, 30, -1, 0), (8, 60, -1, -1), (0, 0, -1, -1), (8, 60, -1, 1), (8, 60, -1, 2)];

    partial void OnRememberPasswordsChanged(bool value)
    {
        Settings.RememberPasswords = value;
        if (!value)
        {
            Settings.PasswordBlobs.Clear();
            Settings.Save();
        }
    }

    partial void OnAccountSignedInChanged(bool value)
    {
        OnPropertyChanged(nameof(ShowHostRegistration));
        OnPropertyChanged(nameof(ShowAccountDevices));
    }

    partial void OnSelectedQualityChanged(int value)
    {
        Settings.DefaultQuality = Math.Clamp(value, 0, QualityPresets.Length - 1);
        if (InSession)
        {
            var preset = QualityPresets[Settings.DefaultQuality];
            Session.SetConfig(preset.BitrateMbps, preset.Fps, preset.Codec, preset.Chroma);
        }
    }

    // ------------------------------------------------------------------
    // Share control
    // ------------------------------------------------------------------

    [RelayCommand]
    private async Task StartShareAsync()
    {
        ShareError = "";
        if (!TryBuildHostConfig(out var config, out var error))
        {
            ShareError = error;
            return;
        }
        SaveSettings();
        ShareRunning = true;
        HostStatus = "正在启动后台...";
        var ok = await Task.Run(() => Hosting.Start(config, PermanentPassword));
        if (!ok)
        {
            ShareRunning = false;
            ShareError = Hosting.LastError ?? "后台启动失败";
            HostStatus = "后台启动失败";
        }
    }

    [RelayCommand]
    private async Task StopShareAsync()
    {
        await Task.Run(Hosting.Stop);
        ShareRunning = false;
        SharePassword = "";
        ShareError = "";
        RelayState = 0;
        HostStatus = "后台未运行";
    }

    [RelayCommand]
    private void RotatePassword()
    {
        Hosting.RotatePassword();
        HostStatus = "正在轮换临时密码...";
    }

    [RelayCommand]
    private void ApplyPermanentPassword()
    {
        if (PermanentPassword.Length is > 0 and (< 4 or > 32))
        {
            ShareError = "永久密码需为 4–32 个字符";
            return;
        }
        ShareError = "";
        Hosting.SetPermanentPassword(PermanentPassword);
        HostStatus = PermanentPassword.Length == 0 ? "已清除永久密码" : "永久密码已更新";
    }

    [RelayCommand]
    private void BuildShareLink()
    {
        var query = new List<string>();
        if (RelayEnabled && !string.IsNullOrWhiteSpace(HostDeviceId))
            query.Add("device_id=" + Uri.EscapeDataString(HostDeviceId.Trim()));
        if (RelayEnabled)
            query.Add("relay=" + Uri.EscapeDataString(Relay));
        if (!int.TryParse(HostPortText, out var port) || port is < 1 or > 65535)
            port = 47800;
        query.Add("port=" + port.ToString(CultureInfo.InvariantCulture));

        if (query.Count == 1)
        {
            // No device ID or relay: share the LAN address so the other side
            // can connect by IP. The first address is the same one the host
            // card shows.
            var host = LocalAddresses.Split(' ', StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
            if (host.Length == 0)
            {
                ShareLink = "";
                ShareQr?.Dispose();
                ShareQr = null;
                HostStatus = "未获取到本机地址，无法生成直连链接";
                return;
            }
            query.Insert(0, "host=" + Uri.EscapeDataString(host));
        }

        ShareLink = "remoteflash://connect?" + string.Join("&", query);
        ShareQr?.Dispose();
        ShareQr = CreateQr(ShareLink);
        HostStatus = "分享链接已生成（不包含访问密码）";
    }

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
                Host = value;
                break;
            case "port":
                PortText = value;
                break;
            case "device_id":
                DeviceId = value;
                break;
            case "relay":
                MasterAddress = ControlSettings.NormalizeMasterAddress(value);
                break;
            }
        }

        SelectedTabIndex = 0;
        OpenQuickConnect();
        SheetMessage = "已从分享链接填入连接信息，补充访问密码即可连接。";
        Notice = "已填入分享链接，请补充访问密码";
        return true;
    }

    [RelayCommand]
    private Task ProbeMasterRelayAsync() => ProbeRelayAsync(Relay, "Master");

    private async Task ProbeRelayAsync(string target, string label)
    {
        if (RelayProbeBusy)
            return;
        var text = target.Trim();
        if (text.Length == 0)
        {
            RelayProbeText = "请先填写 Master 地址";
            return;
        }
        if (!TryParseEndpoint(text, out var host, out var port))
        {
            RelayProbeText = "Master 地址格式无效";
            return;
        }

        RelayProbeBusy = true;
        RelayProbeText = $"正在测试 {host}:{port}...";
        try
        {
            var addresses = await Dns.GetHostAddressesAsync(host);
            if (addresses.Length == 0)
            {
                RelayProbeText = "无法解析中继地址";
                return;
            }

            Exception? lastError = null;
            foreach (var address in addresses)
            {
                var stopwatch = Stopwatch.StartNew();
                try
                {
                    using var client = new TcpClient(address.AddressFamily);
                    using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(3));
                    await client.ConnectAsync(address, port, cts.Token);
                    stopwatch.Stop();
                    RelayProbeText = $"{label} {host}:{port} · {stopwatch.ElapsedMilliseconds} ms";
                    return;
                }
                catch (Exception error) when (error is SocketException or OperationCanceledException)
                {
                    lastError = error;
                }
            }

            RelayProbeText = lastError is OperationCanceledException
                ? $"{label} {host}:{port} · 连接超时"
                : $"{label} {host}:{port} · {lastError?.Message ?? "无法连接"}";
        }
        catch (Exception error)
        {
            RelayProbeText = $"{label} {host}:{port} · {error.Message}";
        }
        finally
        {
            RelayProbeBusy = false;
        }
    }

    private static bool TryParseEndpoint(string text, out string host, out int port)
    {
        host = text;
        port = 47810;
        if (text.StartsWith('['))
        {
            var end = text.IndexOf(']');
            if (end <= 1)
                return false;
            host = text[1..end];
            if (end + 1 < text.Length && text[end + 1] == ':')
                return int.TryParse(text[(end + 2)..], out port) && port is > 0 and <= 65535;
            return true;
        }

        var colon = text.LastIndexOf(':');
        if (colon > 0 && text.IndexOf(':') == colon)
        {
            host = text[..colon];
            return int.TryParse(text[(colon + 1)..], out port) && port is > 0 and <= 65535;
        }
        return true;
    }

    private static Bitmap? CreateQr(string text)
    {
        try
        {
            using var generator = new QRCodeGenerator();
            using var data = generator.CreateQrCode(text, QRCodeGenerator.ECCLevel.M);
            var png = new PngByteQRCode(data).GetGraphic(8);
            using var stream = new MemoryStream(png);
            return new Bitmap(stream);
        }
        catch (Exception)
        {
            return null;
        }
    }

    [RelayCommand]
    private async Task ApplyHostSettingsAsync()
    {
        ShareError = "";
        if (!TryBuildHostConfig(out var config, out var error))
        {
            ShareError = error;
            return;
        }
        SaveSettings();
        if (ShareRunning)
        {
            HostStatus = "设置已变更，正在重启后台...";
            var ok = await Task.Run(() => Hosting.Start(config, PermanentPassword));
            if (!ok)
            {
                ShareError = Hosting.LastError ?? "后台启动失败";
                ShareRunning = false;
            }
        }
        else
        {
            HostStatus = "设置已保存";
        }
        if (ShareRunning)
            Hosting.SetTempPasswordMode(TempPasswordDaily ? 1 : 0);
    }

    private bool TryBuildHostConfig(out HostConfig config, out string error)
    {
        config = null!;
        error = "";
        if (!int.TryParse(HostPortText, out var port) || port is < 1 or > 65535)
        {
            error = "主机端口必须在 1–65535 之间";
            return false;
        }
        if (!int.TryParse(HostMonitorText, out var monitor) || monitor < 0)
        {
            error = "显示器序号无效";
            return false;
        }
        if (PermanentPassword.Length is > 0 and (< 4 or > 32))
        {
            error = "永久密码需为 4–32 个字符";
            return false;
        }
        if (MasterAddress.Trim().Length > 0 && !RelayEnabled)
        {
            error = "中继地址格式无效，请检查「设置 → 连接方式」";
            return false;
        }
        // Without a relay the host only accepts direct LAN connections; drop a
        // stale access key / forced-relay setting instead of failing or
        // forwarding a meaningless endpoint.
        var relay = RelayEnabled ? Relay : "";
        var relayKey = RelayEnabled ? MasterKey.Trim() : "";
        var forceRelay = RelayEnabled && HostForceRelay;
        if (relayKey.Any(char.IsWhiteSpace))
        {
            error = "中继访问密钥不能包含空格（服务模式按空格分隔参数）";
            return false;
        }
        // 0 / "auto" mean "no host override": the host follows the display and
        // its encoder, while each client sends its own media requirement.
        config = new HostConfig(port, 0, 0, "auto", "auto", monitor, HostAdaptive, relay,
                                relayKey, forceRelay, TempPasswordDaily ? 1 : 0);
        return true;
    }

    private void OnHostEvent(string name, string value)
    {
        Dispatcher.UIThread.Post(() =>
        {
            switch (name)
            {
            case "password":
                SharePassword = value;
                break;
            case "device-id":
                HostDeviceId = value;
                break;
            case "host-fingerprint":
                HostFingerprint = value;
                break;
            case "relay":
                switch (value)
                {
                case "registering":
                    RelayState = 1;
                    HostStatus = "正在注册到中继...";
                    break;
                case "registered":
                    RelayState = 2;
                    HostStatus = "已注册到中继";
                    break;
                case "unauthorized":
                    HostStatus = "中继拒绝了凭据：检查中继密钥或账号登录";
                    break;
                case "id-mismatch":
                    HostStatus = "设备 ID 已绑定到其他主机身份";
                    break;
                }
                break;
            case "state":
                HostStatus = value switch
                {
                    "capturing" => "正在初始化采集",
                    "listening" => "等待客户端连接",
                    "connected" => "客户端已连接",
                    "streaming" => "正在推流",
                    _ => HostStatus,
                };
                break;
            case "service":
                HandleServiceEvent(value);
                break;
            }
        });
    }

    private void HandleServiceEvent(string value)
    {
        if (value == "starting")
        {
            ShareRunning = true;
            ShareError = "";
            HostStatus = "正在启动后台...";
        }
        else if (value == "running")
        {
            ShareRunning = true;
            ShareError = "";
            HostStatus = "后台已启动";
        }
        else if (value == "elevated")
        {
            ShareError = "";
            if (!ShareRunning)
                HostStatus = "已获得管理员授权，正在启动后台...";
        }
        else if (value == "waiting-session")
        {
            ShareRunning = true;
            ShareError = "";
            HostStatus = "等待控制台用户登录后才能启动共享";
        }
        else if (value == "stopped")
        {
            ShareRunning = false;
            SharePassword = "";
            RelayState = 0;
            HostStatus = "后台未运行";
        }
        else if (value.StartsWith("exited ", StringComparison.Ordinal))
        {
            ShareRunning = false;
            SharePassword = "";
            RelayState = 0;
            ShareError = "后台异常退出，将自动重启";
            HostStatus = "后台异常退出，将自动重启";
        }
        else if (value.StartsWith("failed ", StringComparison.Ordinal))
        {
            ShareRunning = false;
            ShareError = value[7..];
            HostStatus = "后台启动失败";
        }
        else if (value.StartsWith("error ", StringComparison.Ordinal))
        {
            var error = value[6..];
            ShareError = error switch
            {
                "elevation-required" => "需要管理员授权才能启动系统服务，请在 UAC 提示中允许",
                "invalid-start" => "服务拒绝了共享参数，请检查设置",
                "invalid-password" => "永久密码需为 4–32 个字符",
                _ => error,
            };
            if (error == "elevation-required")
                HostStatus = "等待管理员授权...";
        }
    }

    private void OnHostLog(string line)
    {
        Dispatcher.UIThread.Post(() =>
        {
            lock (_logLock)
            {
                _logLines.Add(line);
                while (_logLines.Count > 400)
                    _logLines.RemoveAt(0);
                HostLog = string.Join('\n', _logLines);
            }
        });
    }

    // ------------------------------------------------------------------
    // Credentials and account control plane
    // ------------------------------------------------------------------

    private static string TargetKey(ConnectionProfile profile) =>
        !string.IsNullOrEmpty(profile.DeviceId) ? profile.DeviceId : $"{profile.Host}:{profile.Port}";

    private string? CachedPassword(string target) =>
        SecretStore.Unprotect(Settings.PasswordBlobs.GetValueOrDefault(target));

    private void CachePassword(string target, string password)
    {
        if (!RememberPasswords || string.IsNullOrEmpty(password))
        {
            Settings.PasswordBlobs.Remove(target);
            RefreshDeviceEntries();
            return;
        }
        // Without a protector the password cannot be stored at all; leave any
        // existing ciphertext alone instead of dropping it.
        if (!SecretStore.Available)
            return;
        var blob = SecretStore.Protect(password);
        if (blob is not null)
            Settings.PasswordBlobs[target] = blob;
        RefreshDeviceEntries();
    }

    private bool CachedTicketValid(string deviceId) =>
        _cachedTicket is { Length: > 0 } &&
        string.Equals(_cachedTicketDevice, deviceId, StringComparison.Ordinal) &&
        _cachedTicketExpiresAt > DateTimeOffset.UtcNow.ToUnixTimeSeconds() + 30;

    private async Task<byte[]?> GetAccountTicketAsync(string deviceId, bool force)
    {
        if (!AccountSignedIn || _accountToken.Length == 0 || AccountServer.Trim().Length == 0 ||
            deviceId.Length != 9)
            return null;
        if (!force && CachedTicketValid(deviceId))
            return _cachedTicket;

        try
        {
            var ticket = await AccountApi.TicketAsync(AccountServer, _accountToken, deviceId);
            _cachedTicket = ticket.Bytes;
            _cachedTicketDevice = deviceId;
            _cachedTicketExpiresAt = ticket.ExpiresAt;
            Session.SetAccountTicket(ticket.Bytes);
            SaveSettings();
            return ticket.Bytes;
        }
        catch (AccountException error) when (error.IsAuthorizationFailure)
        {
            _accountToken = "";
            _cachedTicket = null;
            _cachedTicketDevice = "";
            _cachedTicketExpiresAt = 0;
            AccountSignedIn = false;
            AccountPlan = "";
            AccountStatus = "账号已停用或登录已失效，请重新登录";
            SaveSettings();
            if (InSession && _accountTicketInUse)
            {
                Error = "账号已停用或登录已失效，远控会话已结束";
                await CloseSessionAsync(true);
            }
            return null;
        }
        catch (Exception)
        {
            // The account server can be temporarily unreachable; a still-valid
            // cached ticket is enough to keep an established session alive.
            return CachedTicketValid(deviceId) ? _cachedTicket : null;
        }
    }

    // Warm the ticket cache from the connect sheet, before the user commits.
    private async Task PrefetchTicketAsync(string deviceId)
    {
        if (!AccountSignedIn || deviceId.Length != 9 || CachedTicketValid(deviceId))
            return;
        await GetAccountTicketAsync(deviceId, false);
    }

    private async Task RefreshAccountTicketAsync(bool notify)
    {
        if (!InSession || !_accountTicketInUse || _activeProfile is not { } profile)
            return;
        if (!AccountSignedIn)
        {
            // The token was cleared by another account call; an account-ticket
            // session must not keep running without a refreshable ticket.
            Error = "账号已停用或登录已失效，远控会话已结束";
            await CloseSessionAsync(true);
            return;
        }
        var now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        if (_cachedTicketExpiresAt > 0 && _cachedTicketExpiresAt - now > 300)
            return;
        var ticket = await GetAccountTicketAsync(profile.DeviceId, true);
        if (notify)
            AccountStatus = ticket is null ? "会话票据刷新失败，稍后重试" : "会话票据已刷新";
    }

    // A definitive 401/403/404 from a call that carries the account token means
    // the account is gone: drop the token and end an account-ticket session
    // instead of leaving it running without a refreshable ticket. Calls that
    // authenticate with something else (enrollment code, device refresh token)
    // must not go through here.
    private async Task HandleAccountAuthFailureAsync(AccountException error)
    {
        AccountStatus = error.Message;
        if (!error.IsAuthorizationFailure)
            return;
        AccountSignedIn = false;
        _accountToken = "";
        SaveSettings();
        if (InSession && _accountTicketInUse)
        {
            Error = "账号已停用或登录已失效，远控会话已结束";
            await CloseSessionAsync(true);
        }
    }

    [RelayCommand]
    private async Task LoginAccountAsync()
    {
        if (AccountBusy)
            return;
        AccountBusy = true;
        AccountStatus = "正在登录...";
        try
        {
            var login = await AccountApi.LoginAsync(AccountServer, AccountEmail, AccountPassword);
            _accountToken = login.Token;
            AccountEmail = login.Email;
            AccountPlan = login.Plan;
            AccountSignedIn = true;
            AccountStatus = $"已登录 {login.Email} · {login.Plan}";
            SaveSettings();
            await RefreshAccountDevicesAsync();
        }
        catch (AccountException error)
        {
            AccountStatus = error.Message;
        }
        finally
        {
            AccountPassword = "";
            AccountBusy = false;
        }
    }

    [RelayCommand]
    private async Task SignupAccountAsync()
    {
        if (AccountBusy)
            return;
        AccountBusy = true;
        AccountStatus = "正在创建账号...";
        try
        {
            var login = await AccountApi.SignupAsync(AccountServer, AccountEmail, AccountPassword);
            _accountToken = login.Token;
            AccountEmail = login.Email;
            AccountPlan = login.Plan;
            AccountSignedIn = true;
            AccountStatus = $"账号已创建并登录 {login.Email} · {login.Plan}";
            SaveSettings();
            await RefreshAccountDevicesAsync();
        }
        catch (AccountException error)
        {
            AccountStatus = error.Message;
        }
        finally
        {
            AccountPassword = "";
            AccountBusy = false;
        }
    }

    [RelayCommand]
    private async Task LogoutAccountAsync()
    {
        if (AccountBusy)
            return;
        AccountBusy = true;
        try
        {
            try
            {
                await AccountApi.LogoutAsync(AccountServer, _accountToken);
            }
            catch (AccountException)
            {
                // Local state is cleared even when the server is unreachable.
            }
            _accountToken = "";
            _cachedTicket = null;
            _cachedTicketDevice = "";
            _cachedTicketExpiresAt = 0;
            AccountSignedIn = false;
            AccountPlan = "";
            AccountDevices.Clear();
            AccountStatus = "已退出登录";
            SaveSettings();
            if (InSession && _accountTicketInUse)
            {
                Error = "账号已退出，远控会话已结束";
                await CloseSessionAsync(true);
            }
        }
        finally
        {
            AccountBusy = false;
        }
    }

    [RelayCommand]
    private async Task RefreshAccountDevicesAsync()
    {
        if (!RelayEnabled || !AccountSignedIn)
            return;
        try
        {
            var devices = await AccountApi.DevicesAsync(AccountServer, _accountToken);
            AccountDevices.Clear();
            foreach (var device in devices)
                AccountDevices.Add(device);
            AccountStatus = devices.Count == 0 ? "账号下还没有注册设备" : $"账号设备已刷新（{devices.Count}）";
        }
        catch (AccountException error)
        {
            await HandleAccountAuthFailureAsync(error);
        }
    }

    private void UpdateAccountHostRegistrationText()
    {
        if (_accountDeviceId.Length == 0)
        {
            AccountHostRegistrationText = "本机尚未注册到账号";
            return;
        }
        var expiry = _accountDeviceCertExpiresAt > 0
            ? DateTimeOffset.FromUnixTimeSeconds(_accountDeviceCertExpiresAt).LocalDateTime.ToString("g", CultureInfo.CurrentCulture)
            : "未知";
        AccountHostRegistrationText = $"设备 {_accountDeviceId} · 证书有效期至 {expiry}";
    }

    [RelayCommand]
    private async Task RegisterHostAsync()
    {
        if (AccountHostBusy)
            return;
        if (!AccountSignedIn || _accountToken.Length == 0)
        {
            AccountStatus = "请先登录账号";
            return;
        }
        if (_accountDeviceId.Length > 0)
        {
            AccountStatus = "本机已注册到账号，请使用「刷新设备证书」或先解除绑定";
            return;
        }
        var name = AccountHostName.Trim();
        if (name.Length is 0 or > 64)
        {
            AccountStatus = "设备名称需为 1–64 个字符";
            return;
        }

        AccountHostBusy = true;
        try
        {
            AccountStatus = "正在读取主机身份...";
            var hostKey = await Hosting.ReadHostPublicKeyAsync();
            if (hostKey is null)
            {
                AccountStatus = Hosting.LastError ?? "无法读取主机身份，请先开始共享一次";
                return;
            }

            AccountStatus = "正在创建设备注册码...";
            var enrollment = await AccountApi.CreateEnrollmentAsync(AccountServer, _accountToken, name);
            AccountStatus = "正在领取设备证书...";
            var claim = await AccountApi.ClaimAsync(AccountServer, enrollment.Code, hostKey, _accountDeviceId);
            if (!await Hosting.WriteAccountCertificateAsync(claim.Cert, claim.DeviceId))
            {
                AccountStatus = Hosting.LastError ?? "写入设备证书失败";
                return;
            }

            _accountDeviceId = claim.DeviceId;
            _accountDeviceRefreshToken = claim.RefreshToken;
            _accountDeviceCertExpiresAt = claim.CertExpiresAt;
            SaveSettings();
            UpdateAccountHostRegistrationText();
            await RefreshAccountDevicesAsync();
            AccountStatus = $"本机已注册为设备 {claim.DeviceId}";
            if (ShareRunning)
            {
                HostStatus = Hosting.Restart()
                    ? "设备证书已更新，正在重启共享..."
                    : "设备证书已写入，下次启动共享生效";
            }
        }
        catch (AccountException error)
        {
            AccountStatus = error.Message;
        }
        finally
        {
            AccountHostBusy = false;
        }
    }

    [RelayCommand]
    private async Task RefreshHostCertificateAsync()
    {
        if (AccountHostBusy)
            return;
        if (!AccountSignedIn || _accountDeviceId.Length == 0 || _accountDeviceRefreshToken.Length == 0)
        {
            AccountStatus = "本机尚未注册到账号";
            return;
        }

        AccountHostBusy = true;
        try
        {
            var hostKey = await Hosting.ReadHostPublicKeyAsync();
            if (hostKey is null)
            {
                AccountStatus = Hosting.LastError ?? "无法读取主机身份";
                return;
            }

            AccountStatus = "正在刷新设备证书...";
            var refreshed = await AccountApi.RefreshCertAsync(
                AccountServer, _accountDeviceId, _accountDeviceRefreshToken, hostKey);
            if (!await Hosting.WriteAccountCertificateAsync(refreshed.Cert, refreshed.DeviceId))
            {
                AccountStatus = Hosting.LastError ?? "写入设备证书失败";
                return;
            }

            _accountDeviceId = refreshed.DeviceId;
            _accountDeviceCertExpiresAt = refreshed.CertExpiresAt;
            SaveSettings();
            UpdateAccountHostRegistrationText();
            AccountStatus = "设备证书已刷新";
            if (ShareRunning)
            {
                HostStatus = Hosting.Restart()
                    ? "设备证书已刷新，正在重启共享..."
                    : "设备证书已刷新，下次启动共享生效";
            }
        }
        catch (AccountException error)
        {
            AccountStatus = error.Message;
        }
        finally
        {
            AccountHostBusy = false;
        }
    }

    [RelayCommand]
    private async Task ClearHostRegistrationAsync()
    {
        if (AccountHostBusy)
            return;

        AccountHostBusy = true;
        try
        {
            if (!await Hosting.ClearAccountCertificateAsync())
            {
                AccountStatus = Hosting.LastError ?? "解除账号绑定失败";
                return;
            }

            _accountDeviceId = "";
            _accountDeviceRefreshToken = "";
            _accountDeviceCertExpiresAt = 0;
            SaveSettings();
            UpdateAccountHostRegistrationText();
            AccountStatus = "已解除本机账号绑定";
            if (ShareRunning)
            {
                HostStatus = Hosting.Restart()
                    ? "已解除账号绑定，正在重启共享..."
                    : "已解除账号绑定，下次启动共享生效";
            }
        }
        finally
        {
            AccountHostBusy = false;
        }
    }

    public async Task ShareAccountDeviceAsync(AccountDevice device, string email, string permission)
    {
        if (!AccountSignedIn)
        {
            AccountStatus = "请先登录账号";
            Notice = AccountStatus;
            return;
        }
        try
        {
            await AccountApi.ShareDeviceAsync(AccountServer, _accountToken, device.DeviceId, email, permission);
            AccountStatus = $"已分享设备 {device.DeviceId} 给 {email}";
        }
        catch (AccountException error)
        {
            await HandleAccountAuthFailureAsync(error);
        }
        Notice = AccountStatus;
    }

    // ------------------------------------------------------------------
    // Unified device list
    // ------------------------------------------------------------------

    // Account devices, saved devices and recent connections all describe "a
    // computer I connect to". One list keeps the connect action in one place,
    // most recently used first, and hides which storage a row came from.
    private void RefreshDeviceEntries()
    {
        var lastSeen = new Dictionary<string, DateTime>(StringComparer.Ordinal);
        foreach (var recent in Recents)
            lastSeen[recent.Target] = recent.LastSeen;

        var ordered = new List<(DateTime Seen, DeviceEntry Entry)>();
        var seen = new HashSet<string>(StringComparer.Ordinal);

        // Account devices are device-ID rows; without a relay they cannot be
        // reached, so they are not part of the direct-only list.
        if (RelayEnabled)
        {
            foreach (var account in AccountDevices)
            {
                if (account.DeviceId.Length == 0 || !seen.Add(account.DeviceId))
                    continue;
                ordered.Add((lastSeen.GetValueOrDefault(account.DeviceId), new DeviceEntry
                {
                    Key = account.DeviceId,
                    Title = account.Name.Length > 0 ? account.Name : $"设备 {account.DeviceId}",
                    Subtitle = account.DeviceId,
                    Source = account.Owner ? "账号设备" : "他人分享",
                    LastSeenText = DescribeLastSeen(lastSeen.GetValueOrDefault(account.DeviceId)),
                    HasSavedPassword = Settings.PasswordBlobs.ContainsKey(account.DeviceId),
                    DeviceId = account.DeviceId,
                    Account = account,
                }));
            }
        }

        foreach (var device in Devices)
        {
            var key = device.Key;
            if (key.Length == 0 || !seen.Add(key))
                continue;
            var byId = device.Id.Length > 0;
            if (byId && !RelayEnabled)
                continue;
            ordered.Add((lastSeen.GetValueOrDefault(key), new DeviceEntry
            {
                Key = key,
                Title = device.Name.Length > 0
                    ? device.Name
                    : byId ? $"设备 {device.Id}" : device.Host,
                Subtitle = byId ? device.Id : $"{device.Host}:{device.Port}",
                Source = device.Group.Length > 0 ? device.Group : "已保存",
                LastSeenText = DescribeLastSeen(lastSeen.GetValueOrDefault(key)),
                HasSavedPassword = Settings.PasswordBlobs.ContainsKey(key),
                DeviceId = device.Id,
                Host = device.Host,
                PortText = device.Port.ToString(CultureInfo.InvariantCulture),
                Saved = device,
            }));
        }

        foreach (var recent in Recents)
        {
            if (recent.Target.Length == 0 || !seen.Add(recent.Target))
                continue;
            var byId = recent.DeviceId.Length > 0;
            if (byId && !RelayEnabled)
                continue;
            ordered.Add((recent.LastSeen, new DeviceEntry
            {
                Key = recent.Target,
                Title = byId ? $"设备 {recent.DeviceId}" : recent.Host,
                Subtitle = byId ? recent.DeviceId : $"局域网直连 · 端口 {recent.Port}",
                Source = "最近连接",
                LastSeenText = DescribeLastSeen(recent.LastSeen),
                HasSavedPassword = Settings.PasswordBlobs.ContainsKey(recent.Target),
                DeviceId = recent.DeviceId,
                Host = recent.Host,
                PortText = recent.Port.ToString(CultureInfo.InvariantCulture),
                Recent = recent,
            }));
        }

        var filter = DeviceFilter.Trim();
        _deviceCount = ordered.Count;
        DeviceEntries.Clear();
        foreach (var (_, entry) in ordered
                     .OrderByDescending(item => item.Seen == default ? DateTime.MinValue : item.Seen))
        {
            if (filter.Length > 0 &&
                !entry.Title.Contains(filter, StringComparison.OrdinalIgnoreCase) &&
                !entry.Subtitle.Contains(filter, StringComparison.OrdinalIgnoreCase) &&
                !entry.Source.Contains(filter, StringComparison.OrdinalIgnoreCase))
                continue;
            DeviceEntries.Add(entry);
        }

        OnPropertyChanged(nameof(HasDevices));
        OnPropertyChanged(nameof(HasAnyDevices));
        OnPropertyChanged(nameof(NoMatches));
        OnPropertyChanged(nameof(DeviceCountText));
    }

    private static string DescribeLastSeen(DateTime when)
    {
        if (when == default)
            return "";
        var span = DateTime.Now - when;
        if (span < TimeSpan.FromMinutes(1))
            return "刚刚连接过";
        if (span < TimeSpan.FromHours(1))
            return $"{(int)span.TotalMinutes} 分钟前连接";
        if (span < TimeSpan.FromDays(1))
            return $"{(int)span.TotalHours} 小时前连接";
        if (span < TimeSpan.FromDays(2))
            return "昨天连接过";
        return $"{when.ToString("MM-dd", CultureInfo.CurrentCulture)} 连接过";
    }

    partial void OnDeviceFilterChanged(string value) => RefreshDeviceEntries();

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

    // Selecting a row opens the detail pane; the mode buttons then feed the
    // same password prompt the inline Connect button uses. Selecting another
    // row only swaps SelectedDevice, so the pane stays put.
    public void OpenDeviceDetail(DeviceEntry? entry)
    {
        if (entry is null)
            return;
        SelectedDevice = entry;
        DeviceDetailOpen = true;
    }

    public void CloseDeviceDetail() => DeviceDetailOpen = false;

    public void StartDeviceMode(DeviceConnectMode mode)
    {
        if (SelectedDevice is not { } entry)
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
        _pendingConnectMode = mode;
        SelectedDevice = entry;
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
        Host = entry.Host;
        PortText = entry.PortText;
        DeviceId = RelayEnabled ? entry.DeviceId : "";
        Password = CachedPassword(entry.Key) ?? "";
        ForceRelay = RelayEnabled && Settings.ConnectForceRelay;
        _sheetPrimary = ConnectFromSheetAsync;
        ShowSheet(connect: true, quick: false, share: false, confirm: false);
        // Fetch the account ticket while the user is typing the password, so
        // the first connect does not wait for an extra round trip.
        _ = PrefetchTicketAsync(entry.DeviceId);
    }

    [RelayCommand]
    private void OpenQuickConnect()
    {
        _pendingConnectMode = DeviceConnectMode.Control;
        SheetIsDanger = false;
        SheetTitle = "快速连接";
        SheetMessage = QuickConnectMessage;
        SheetTarget = "";
        SheetPrimaryText = "连接";
        Password = "";
        if (!RelayEnabled)
            DeviceId = "";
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
        if (!InSession)
            return;
        SheetIsDanger = true;
        SheetTitle = "断开连接？";
        SheetMessage = "远控会话将结束并返回设备列表，被控电脑的共享不受影响。";
        SheetPrimaryText = "断开";
        _sheetPrimary = () => CloseSessionAsync(false);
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
        _pendingConnectMode = DeviceConnectMode.Control;
        _pendingFileTransfer = false;
        SheetVisible = false;
    }

    private async Task ConnectFromSheetAsync()
    {
        if (Host.Trim().Length == 0 && (!RelayEnabled || DeviceId.Trim().Length == 0))
        {
            SheetError = RelayEnabled ? "请输入设备 ID 或主机地址" : "请输入主机地址";
            return;
        }
        if (!int.TryParse(PortText, out var port) || port is < 1 or > 65535)
        {
            SheetError = "端口必须在 1–65535 之间";
            return;
        }
        if (Password.Length is < 4 or > 32)
        {
            SheetError = "访问密码需为 4–32 个字符";
            return;
        }
        SheetVisible = false;
        Notice = "";
        Error = "";
        await ConnectAsync();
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
            await ShareAccountDeviceAsync(device, email, "control");
    }

    [RelayCommand]
    private void DeleteEntry(DeviceEntry? entry)
    {
        if (entry is null)
            return;
        if (SelectedDevice == entry)
            DeviceDetailOpen = false;
        if (entry.Saved is { } device)
        {
            DeleteDevice(device);
        }
        else if (entry.Recent is { } recent)
        {
            // A recent-only row is just a remembered connection: dropping it also
            // drops the cached password so the row does not come back with a
            // password attached.
            Recents.Remove(recent);
            Settings.PasswordBlobs.Remove(recent.Target);
            SaveSettings();
            RefreshDeviceEntries();
        }
        else
        {
            return;
        }
        Notice = $"已从设备列表移除 {entry.Title}";
    }

    [RelayCommand]
    private void ForgetEntryPassword(DeviceEntry? entry)
    {
        if (entry is null || entry.Key.Length == 0)
            return;
        if (SelectedDevice == entry)
            DeviceDetailOpen = false;
        Settings.PasswordBlobs.Remove(entry.Key);
        SaveSettings();
        Notice = $"已清除 {entry.Title} 的缓存密码";
        RefreshDeviceEntries();
    }

    // ------------------------------------------------------------------
    // Devices and recent connections
    // ------------------------------------------------------------------

    [RelayCommand]
    private void AddDevice()
    {
        var target = NewDeviceId.Trim();
        var name = NewDeviceName.Trim();
        var group = NewDeviceGroup.Trim();
        if (target.Length == 0)
        {
            DeviceError = RelayEnabled
                ? "填设备 ID（9 位数字），或局域网主机地址（如 192.168.1.20）"
                : "填局域网主机地址（如 192.168.1.20）";
            return;
        }

        // A 9-digit target is a device ID (cross-network via the relay);
        // anything else is a LAN address stored with its port.
        if (target.Length == 9 && target.All(char.IsAsciiDigit))
        {
            if (!RelayEnabled)
            {
                DeviceError = "未配置中继，不能使用设备 ID；请填局域网主机地址，或先在「设置 → 连接方式」配置中继";
                return;
            }
            var existing = Devices.FirstOrDefault(d => d.Id == target);
            if (existing is null)
                Devices.Add(new ManagedDevice { Id = target, Name = name, Group = group });
            else
            {
                existing.Name = name;
                existing.Group = group;
                RefreshDeviceEntries();
            }
            Notice = $"已添加设备 {target}";
            FinishAddingDevice();
            return;
        }

        if (!TryParseLanTarget(target, out var host, out var explicitPort))
        {
            DeviceError = "主机地址不能包含空格；端口请填在下面的端口栏";
            return;
        }
        var portText = explicitPort > 0 ? explicitPort.ToString(CultureInfo.InvariantCulture) : NewDevicePort;
        if (!int.TryParse(portText, out var port) || port is < 1 or > 65535)
        {
            DeviceError = "端口必须在 1–65535 之间";
            return;
        }
        var device = Devices.FirstOrDefault(d => d.Id.Length == 0 &&
                                                 string.Equals(d.Host, host, StringComparison.OrdinalIgnoreCase) &&
                                                 d.Port == port);
        if (device is null)
            Devices.Add(new ManagedDevice { Host = host, Port = port, Name = name, Group = group });
        else
        {
            device.Name = name;
            device.Group = group;
            RefreshDeviceEntries();
        }
        Notice = $"已添加设备 {host}:{port}";
        FinishAddingDevice();
    }

    // Accepts "192.168.1.20" or "192.168.1.20:47800"; a bare IPv6 literal keeps
    // its colons and takes the port from the dedicated field.
    private static bool TryParseLanTarget(string text, out string host, out int port)
    {
        host = text;
        port = 0;
        if (text.Any(char.IsWhiteSpace))
            return false;
        var colon = text.LastIndexOf(':');
        if (colon > 0 && text.IndexOf(':') == colon)
        {
            if (!int.TryParse(text[(colon + 1)..], out var parsed))
                return false;
            host = text[..colon];
            port = parsed;
        }
        return host.Length > 0;
    }

    private void FinishAddingDevice()
    {
        NewDeviceId = "";
        NewDeviceName = "";
        NewDeviceGroup = "";
        DeviceError = "";
        AddPanelOpen = false;
        SaveSettings();
    }

    [RelayCommand]
    private void DeleteDevice(ManagedDevice? device)
    {
        if (device is null)
            return;
        Devices.Remove(device);
        Settings.PasswordBlobs.Remove(device.Key);
        SaveSettings();
        RefreshDeviceEntries();
    }

    [RelayCommand]
    private void ClearRecents()
    {
        Recents.Clear();
        SaveSettings();
        RefreshDeviceEntries();
        Status = "已清空最近连接";
    }

    [RelayCommand]
    private void ClearKnownHosts()
    {
        try
        {
            var path = Path.Combine(SessionController.StateDirectory, "known_hosts");
            if (File.Exists(path))
                File.Delete(path);
            Status = "已清除已信任主机指纹，下次直连会重新确认";
        }
        catch (IOException)
        {
            Status = "无法清除 known_hosts";
        }
        catch (UnauthorizedAccessException)
        {
            Status = "无法清除 known_hosts";
        }
    }

    [RelayCommand]
    private void ClearSavedPasswords()
    {
        Settings.PasswordBlobs.Clear();
        SaveSettings();
        Status = "已清除所有缓存密码";
        RefreshDeviceEntries();
    }

    private void RecordRecent(ConnectionProfile profile)
    {
        var target = !string.IsNullOrEmpty(profile.DeviceId) ? profile.DeviceId : $"{profile.Host}:{profile.Port}";
        var existing = Recents.FirstOrDefault(r => string.Equals(r.Target, target, StringComparison.Ordinal));
        if (existing is not null)
            Recents.Remove(existing);
        Recents.Insert(0, new RecentConnection
        {
            Target = target,
            Host = profile.Host,
            Port = profile.Port,
            DeviceId = profile.DeviceId,
            LastSeen = DateTime.Now,
        });
        while (Recents.Count > 20)
            Recents.RemoveAt(Recents.Count - 1);
        SaveSettings();
    }

    // ------------------------------------------------------------------
    // Client session
    // ------------------------------------------------------------------

    [RelayCommand]
    private async Task ConnectAsync()
    {
        if (IsBusy || InSession)
            return;
        Error = "";
        var host = Host.Trim();
        var id = RelayEnabled ? DeviceId.Trim() : "";
        if (host.Length == 0 && id.Length == 0)
        {
            Error = RelayEnabled ? "请输入主机地址或设备 ID" : "请输入主机地址";
            return;
        }
        if (!int.TryParse(PortText, out var port) || port is < 1 or > 65535)
        {
            Error = "端口必须在 1–65535 之间";
            return;
        }
        if (Password.Length is < 4 or > 32)
        {
            Error = "密码需为 4–32 个字符";
            return;
        }

        IsBusy = true;
        Status = "正在启动...";
        byte[]? accountTicket = null;
        if (AccountSignedIn && id.Length > 0)
        {
            Status = "正在申请会话票据...";
            accountTicket = await GetAccountTicketAsync(id, false);
            if (accountTicket is null)
            {
                IsBusy = false;
                Status = "未连接";
                Error = "无法从账号服务器获取会话票据，请检查登录状态或网络";
                return;
            }
        }

        var mode = _pendingConnectMode;
        _pendingConnectMode = DeviceConnectMode.Control;
        _pendingFileTransfer = mode == DeviceConnectMode.Files;

        var profile = new ConnectionProfile
        {
            Host = host,
            Port = port,
            Password = Password,
            Relay = RelayEnabled ? Relay : "",
            RelayKey = RelayEnabled ? MasterKey.Trim() : "",
            DeviceId = id,
            ForceRelay = RelayEnabled && ForceRelay,
            CodecCaps = CodecCaps,
            AccountTicket = accountTicket,
        };
        _activeProfile = profile;
        _reconnectAttempts = 0;
        _nextRestartUtc = DateTime.MaxValue;
        _dropDetectedUtc = DateTime.MinValue;
        _restartInFlight = false;
        _everConnected = false;
        SaveSettings();

        var started = await Session.StartAsync(profile);
        IsBusy = false;
        if (!started)
        {
            _pendingFileTransfer = false;
            WatchMode = false;
            Error = "无法启动会话（网络套接字创建失败）";
            Status = "未连接";
            return;
        }

        InSession = true;
        WatchMode = mode == DeviceConnectMode.Watch;
        _connected = false;
        SessionConnected = false;
        _closing = false;
        _autoAcceptedFingerprint = null;
        _accountTicketInUse = accountTicket is not null;
        TargetText = id.Length > 0 ? $"设备 {id}" : $"{host}:{port}";
        Status = "正在连接…";
        _connectStartedUtc = DateTime.UtcNow;
        _deadline = _connectStartedUtc.AddSeconds(25);
        CachePassword(TargetKey(profile), Password);
        SaveSettings();
        var preset = QualityPresets[Math.Clamp(SelectedQuality, 0, QualityPresets.Length - 1)];
        Session.SetConfig(preset.BitrateMbps, preset.Fps, preset.Codec, preset.Chroma);
        _stateTimer.Start();
        _statsTimer.Start();
        _cursorTimer.Start();
        if (_accountTicketInUse)
            _accountTimer.Start();
    }

    [RelayCommand]
    private Task DisconnectAsync() => CloseSessionAsync(false);

    [RelayCommand]
    private void AcceptFingerprint()
    {
        Session.RespondHostKey(true);
        PromptVisible = false;
        Status = "正在验证主机指纹...";
        _deadline = DateTime.UtcNow.AddSeconds(25);
    }

    [RelayCommand]
    private void RejectFingerprint()
    {
        Session.RespondHostKey(false);
        PromptVisible = false;
    }

    [RelayCommand]
    private void ReleaseKeys() => Session.ReleaseAll();

    [RelayCommand]
    private void RequestKeyFrame() => Session.RequestKeyFrame();

    public void NotifyNetworkChanged()
    {
        Session.NotifyNetworkChanged();
        // If a reconnect is waiting, a new interface can make the current
        // rendezvous work immediately; do not wait out the whole window.
        if (InSession && _dropDetectedUtc != DateTime.MinValue && !_restartInFlight)
            _nextRestartUtc = DateTime.UtcNow + TimeSpan.FromSeconds(2);
    }

    public void SetBackground(bool background)
    {
        if (!InSession)
            return;
        if (background)
        {
            Session.ReleaseAll();
            Session.SetConfig(1, 5, -1, -1);
        }
        else
        {
            var preset = QualityPresets[Math.Clamp(SelectedQuality, 0, QualityPresets.Length - 1)];
            Session.SetConfig(preset.BitrateMbps, preset.Fps, preset.Codec, preset.Chroma);
            Session.RequestKeyFrame();
        }
    }

    private void PollState()
    {
        if (!InSession || _closing)
            return;

        var prompt = Session.ReadHostKeyPrompt();
        if (prompt is not null)
        {
            if (AutoAcceptFingerprint)
            {
                if (_autoAcceptedFingerprint != prompt.Fingerprint)
                {
                    _autoAcceptedFingerprint = prompt.Fingerprint;
                    AcceptFingerprint();
                }
                else
                {
                    _deadline = DateTime.UtcNow.AddSeconds(25);
                }
                return;
            }
            if (PromptTarget != prompt.Target || PromptFingerprint != prompt.Fingerprint)
            {
                PromptTarget = prompt.Target;
                PromptFingerprint = prompt.Fingerprint;
                PromptVisible = true;
            }
            _deadline = DateTime.UtcNow.AddSeconds(25);
            return;
        }
        PromptVisible = false;

        if (Session.Connected)
        {
            if (!_connected)
            {
                _connected = true;
                SessionConnected = true;
                Status = "已连接";
                Error = "";
                _everConnected = true;
                _reconnectAttempts = 0;
                _dropDetectedUtc = DateTime.MinValue;
                _nextRestartUtc = DateTime.MaxValue;
                if (_activeProfile is { } profile)
                    RecordRecent(profile);
                if (_pendingFileTransfer)
                {
                    _pendingFileTransfer = false;
                    SendFileRequested?.Invoke();
                }
                if (Environment.GetEnvironmentVariable("REMOTEFLASH_AUTOTEST_INPUT") == "1" &&
                    !_inputSelfTestStarted)
                {
                    _inputSelfTestStarted = true;
                    _ = RunInputSelfTestAsync();
                }
            }
            return;
        }

        // A live session lost its path. The native session keeps its keys and
        // re-rendezvouses on its own; give it a window before restarting the
        // whole session.
        if (_connected)
        {
            _connected = false;
            SessionConnected = false;
            _dropDetectedUtc = DateTime.UtcNow;
            ScheduleRestart(DateTime.UtcNow + NativeRecoveryWindow, backoffFirst: false);
            Status = "连接中断，正在重连…";
            Error = "";
            return;
        }

        var reason = Session.FailReason;
        // Auth, fingerprint and protocol failures cannot start working with the
        // same input, and retrying them spends the host's auth budget. Only a
        // socket failure is transient.
        if (reason != 0 && reason != (int)SessionFail.Socket)
        {
            Error = SessionFailText.Describe(reason);
            _ = CloseSessionAsync(true);
            return;
        }

        if (_dropDetectedUtc == DateTime.MinValue)
        {
            if (reason == (int)SessionFail.Socket)
            {
                _dropDetectedUtc = DateTime.UtcNow;
                if (!ScheduleRestart(DateTime.UtcNow, backoffFirst: true))
                {
                    Error = SessionFailText.Describe(reason);
                    _ = CloseSessionAsync(true);
                    return;
                }
            }
            else if (DateTime.UtcNow > _deadline)
            {
                // Never connected: a bounded number of retries happens before
                // the stage-specific timeout is shown.
                _dropDetectedUtc = DateTime.UtcNow;
                if (!ScheduleRestart(DateTime.UtcNow, backoffFirst: true))
                {
                    Error = ConnectStageText.DescribeTimeout(Session.ReadConnectStage());
                    _ = CloseSessionAsync(true);
                    return;
                }
            }
            else
            {
                ShowConnectProgress();
                return;
            }
        }

        // Reconnecting: wait out the current attempt and its backoff, then
        // restart the session. A restart re-resolves DNS and reloads the
        // account ticket, which the in-place native recovery cannot do.
        if (_restartInFlight || DateTime.UtcNow < _deadline || DateTime.UtcNow < _nextRestartUtc)
        {
            ShowReconnectProgress();
            return;
        }
        _ = RestartSessionAsync();
    }

    // 1/2/4/8 s between full restarts; `nextAttempt` is the index of the
    // restart about to run (0 = first).
    private static TimeSpan ReconnectDelay(int nextAttempt) =>
        TimeSpan.FromSeconds(Math.Min(8, 1 << Math.Min(nextAttempt, 3)));

    // Queue the next restart after `attemptEnds`. The first restart after a
    // live drop does not add a backoff: the native recovery window already is
    // the wait.
    private bool ScheduleRestart(DateTime attemptEnds, bool backoffFirst)
    {
        if (!_everConnected && _reconnectAttempts >= InitialRetryLimit)
            return false;
        _deadline = attemptEnds;
        var delay = !backoffFirst && _reconnectAttempts == 0 ? TimeSpan.Zero : ReconnectDelay(_reconnectAttempts);
        _nextRestartUtc = attemptEnds + delay;
        return true;
    }

    private async Task RestartSessionAsync()
    {
        if (_restartInFlight || !InSession || _activeProfile is null)
            return;
        if (!_everConnected && _reconnectAttempts >= InitialRetryLimit)
        {
            Error = ConnectStageText.DescribeTimeout(Session.ReadConnectStage());
            await CloseSessionAsync(true);
            return;
        }
        var profile = _activeProfile;
        _restartInFlight = true;
        try
        {
            if (_accountTicketInUse && profile.DeviceId.Length > 0)
            {
                var ticket = await GetAccountTicketAsync(profile.DeviceId, false);
                if (!InSession || _closing)
                    return;
                if (ticket is null)
                {
                    // Keep the native session's last ticket; the account timer
                    // refreshes it. Try again later instead of spinning.
                    _deadline = DateTime.UtcNow;
                    _nextRestartUtc = DateTime.UtcNow.AddSeconds(15);
                    return;
                }
                profile = new ConnectionProfile
                {
                    Host = profile.Host,
                    Port = profile.Port,
                    Password = profile.Password,
                    Relay = profile.Relay,
                    RelayKey = profile.RelayKey,
                    DeviceId = profile.DeviceId,
                    ForceRelay = profile.ForceRelay,
                    CodecCaps = profile.CodecCaps,
                    AccountTicket = ticket,
                };
                _activeProfile = profile;
            }
            // The user may have disconnected, or the native session may have
            // recovered on its own, while the ticket request was in flight.
            if (!InSession || _closing || Session.Connected)
                return;
            _reconnectAttempts++;
            var started = await Session.StartAsync(profile);
            // A disconnect that raced this restart must win.
            if (!InSession || _closing)
            {
                await Session.StopAsync();
                return;
            }
            _deadline = DateTime.UtcNow + RestartWindow;
            _connectStartedUtc = DateTime.UtcNow;
            _nextRestartUtc = _deadline + ReconnectDelay(_reconnectAttempts);
            Error = started ? "" : "无法启动会话（网络套接字创建失败），稍后重试";
        }
        finally
        {
            _restartInFlight = false;
        }
    }

    // Name the leg the attempt is on and how long it has taken, so a slow
    // relay lookup is distinguishable from a host that never answers.
    private void ShowConnectProgress()
    {
        var label = ConnectStageText.Describe(Session.ReadConnectStage());
        if (label.Length == 0)
            return;
        var elapsed = (DateTime.UtcNow - _connectStartedUtc).TotalSeconds;
        Status = $"{label}… {elapsed:F1}s";
    }

    private void ShowReconnectProgress()
    {
        var label = ConnectStageText.Describe(Session.ReadConnectStage());
        var prefix = _everConnected ? "重连中" : "重试中";
        var elapsed = (DateTime.UtcNow - _dropDetectedUtc).TotalSeconds;
        Status = label.Length > 0 ? $"{prefix}… {label} {elapsed:F0}s" : $"{prefix}… {elapsed:F0}s";
    }

    private void PollCursor()
    {
        if (!InSession)
            return;
        if (Session.RefreshCursor() is not { } cursor)
            return;
        CursorX = cursor.X;
        CursorY = cursor.Y;
        CursorVisible = cursor.Visible;
        CursorShape = cursor.Shape;
    }

    private void PollStats()
    {
        if (!InSession || !Session.Refresh())
            return;
        var s = Session.Stats;
        if (s.VideoWidth > 0 && s.VideoHeight > 0)
        {
            VideoWidth = s.VideoWidth;
            VideoHeight = s.VideoHeight;
            VideoAspect = (double)s.VideoWidth / s.VideoHeight;
        }
        var rtt = s.RttMs < 0 ? "-" : s.RttMs.ToString("F1", CultureInfo.InvariantCulture);
        var lossPercent = (s.PathLossPermille / 10.0).ToString("F1", CultureInfo.InvariantCulture);
        if (Environment.GetEnvironmentVariable("REMOTEFLASH_STATS_STDOUT") == "1")
        {
            Console.WriteLine(
                $"stats decoded={s.DecodedFps} rendered={s.RenderedFps} " +
                $"mbps={s.MegabitsPerSecond.ToString("F1", CultureInfo.InvariantCulture)} " +
                $"rtt={rtt} quality={s.QualityScore} lost={s.PacketsLost} nacks={s.NacksSent}");
        }
        StatsText =
            $"{s.DecodedFps} fps · {s.MegabitsPerSecond.ToString("F1", CultureInfo.InvariantCulture)} Mbps · " +
            $"decode {s.DecodeMs.ToString("F1", CultureInfo.InvariantCulture)} ms\n" +
            $"rtt {rtt} ms · {s.PathName} · quality {s.QualityScore}/1000 · loss {lossPercent}%\n" +
            $"lost {s.PacketsLost} packets · nacks {s.NacksSent} · backlog drops {s.BacklogDrops}";
        if (Session.TryGetMediaInfo(out var codecCaps, out _, out var hostMaxFps, out var hostMaxMbps))
        {
            // kCodecCapHevc = 1 << 1 in protocol.h.
            var codecs = (codecCaps & 2) != 0 ? "HEVC" : "H.264";
            StatsText += $"\nhost {codecs} · up to {hostMaxFps} fps" +
                         (hostMaxMbps > 0 ? $" · {hostMaxMbps} Mbps ceiling" : " · adaptive");
        }

        if (Session.TryGetFileProgress(out var done, out var total, out var queued))
        {
            var name = Session.CurrentFileName();
            if (name is not null)
            {
                var percent = total > 0 ? done * 100.0 / total : 0;
                FileProgressText =
                    $"文件 {name} · {done / 1024.0 / 1024.0:F1}/{total / 1024.0 / 1024.0:F1} MiB " +
                    $"({percent:F0}%)" + (queued > 0 ? $" · 队列 {queued}" : "");
            }
            else
            {
                FileProgressText = Session.FileFailReason() switch
                {
                    1 => "文件传输失败：无法读取本地文件",
                    2 => "文件传输被主机拒绝",
                    3 => "文件传输失败：主机写入失败",
                    4 => "文件传输超时，已停止",
                    _ => "",
                };
            }
        }
    }

    private async Task CloseSessionAsync(bool keepError)
    {
        if (_closing)
            return;
        _closing = true;
        // The disconnect confirmation belongs to the session, so whatever ends
        // it (the sheet button, a timeout or an auth failure) must take the
        // sheet down too; otherwise it stays over the device list.
        if (SheetIsConfirm)
        {
            _sheetPrimary = null;
            SheetVisible = false;
        }
        _stateTimer.Stop();
        _statsTimer.Stop();
        _cursorTimer.Stop();
        _accountTimer.Stop();
        InSession = false;
        IsBusy = false;
        PromptVisible = false;
        _connected = false;
        SessionConnected = false;
        _accountTicketInUse = false;
        CursorVisible = false;
        StatsText = "";
        WatchMode = false;
        _pendingFileTransfer = false;
        _pendingConnectMode = DeviceConnectMode.Control;
        Session.SetKeyboardCapture(false);
        Session.ReleaseAll();
        await Session.StopAsync();
        Status = keepError ? "已断开" : "未连接";
        if (!keepError)
            Error = "";
        _reconnectAttempts = 0;
        _dropDetectedUtc = DateTime.MinValue;
        _nextRestartUtc = DateTime.MaxValue;
        _restartInFlight = false;
        _everConnected = false;
        _closing = false;
    }

    public string? TakeRemoteClipboard() => Session.FetchClipboard();

    public int SendClipboard(string text) => Session.PostClipboard(text);

    public void ReportStatus(string message) => Status = message;

    // Automation/CI hook: the desktop head can prefill and connect without
    // driving the UI. Unset variables keep the interactive defaults.
    public bool ApplyEnvironment()
    {
        // Appearance override for screenshots and smoke tests; not persisted.
        var appearance = Environment.GetEnvironmentVariable("REMOTEFLASH_APPEARANCE");
        if (!string.IsNullOrEmpty(appearance))
            ApplyAppearance(appearance.ToLowerInvariant() switch
            {
                "light" => 1,
                "dark" => 2,
                _ => 0,
            });
        var permanent = Environment.GetEnvironmentVariable("REMOTEFLASH_PERMANENT_PASSWORD");
        if (!string.IsNullOrEmpty(permanent))
            PermanentPassword = permanent;
        var host = Environment.GetEnvironmentVariable("REMOTEFLASH_HOST");
        var port = Environment.GetEnvironmentVariable("REMOTEFLASH_PORT");
        var password = Environment.GetEnvironmentVariable("REMOTEFLASH_PASSWORD");
        var id = Environment.GetEnvironmentVariable("REMOTEFLASH_DEVICE_ID");
        var relay = Environment.GetEnvironmentVariable("REMOTEFLASH_RELAY");
        var relayKey = Environment.GetEnvironmentVariable("REMOTEFLASH_RELAY_KEY");
        var accountServer = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCOUNT_SERVER");
        var accountEmail = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCOUNT_EMAIL");
        var accountPassword = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCOUNT_PASSWORD");
        if (string.IsNullOrEmpty(host) && string.IsNullOrEmpty(id))
            return false;
        if (!string.IsNullOrEmpty(host))
            Host = host;
        if (!string.IsNullOrEmpty(port) && int.TryParse(port, out _))
            PortText = port;
        if (!string.IsNullOrEmpty(password))
            Password = password;
        if (!string.IsNullOrEmpty(id))
            DeviceId = id;
        if (!string.IsNullOrEmpty(relay))
            MasterAddress = ControlSettings.NormalizeMasterAddress(relay);
        else if (!string.IsNullOrEmpty(accountServer))
            MasterAddress = ControlSettings.HostFromAccountUrl(accountServer);
        if (!string.IsNullOrEmpty(relayKey))
            MasterKey = relayKey;
        if (!string.IsNullOrEmpty(accountEmail))
            AccountEmail = accountEmail;
        if (!string.IsNullOrEmpty(accountPassword))
            AccountPassword = accountPassword;
        AutoAcceptFingerprint = Environment.GetEnvironmentVariable("REMOTEFLASH_ACCEPT_FINGERPRINT") == "1";
        return !string.IsNullOrEmpty(password);
    }

    private async Task RunInputSelfTestAsync()
    {
        Console.WriteLine("rf: input self-test start");
        await Task.Delay(1500);
        if (!InSession)
        {
            Console.WriteLine("rf: input self-test aborted (no session)");
            return;
        }
        for (var i = 0; i < 3; ++i)
        {
            Session.MouseMove(0.5, 0.5);
            Session.MouseButton(0, true, 0.5, 0.5);
            Session.MouseButton(0, false, 0.5, 0.5);
            var usage = PhysicalKeyMap.ToHidUsage(Avalonia.Input.PhysicalKey.A);
            if (usage != 0)
            {
                Session.KeyHid(PhysicalKeyMap.KeyboardPage, usage, true);
                Session.KeyHid(PhysicalKeyMap.KeyboardPage, usage, false);
            }
            Console.WriteLine($"rf: input self-test round {i}, usage {usage}");
            await Task.Delay(700);
        }
    }

    private static string GetLocalAddresses()
    {
        try
        {
            var addresses = NetworkInterface.GetAllNetworkInterfaces()
                .Where(n => n.OperationalStatus == OperationalStatus.Up)
                .SelectMany(n => n.GetIPProperties().UnicastAddresses)
                .Select(a => a.Address)
                .Where(a => a.AddressFamily == AddressFamily.InterNetwork && !IPAddress.IsLoopback(a))
                .Select(a => a.ToString())
                .Distinct()
                .OrderBy(a => a.StartsWith("100.", StringComparison.Ordinal) ? 0
                    : a.StartsWith("10.", StringComparison.Ordinal) || a.StartsWith("192.168.", StringComparison.Ordinal)
                        ? 1
                        : 2)
                .ThenBy(a => a);
            return string.Join("  ", addresses);
        }
        catch (NetworkInformationException)
        {
            return "";
        }
    }

    public void Dispose()
    {
        _stateTimer.Stop();
        _statsTimer.Stop();
        _cursorTimer.Stop();
        _accountTimer.Stop();
        ShareQr?.Dispose();
        ShareQr = null;
        Hosting.HostEvent -= OnHostEvent;
        Hosting.LogReceived -= OnHostLog;
        Hosting.Dispose();
        Session.Dispose();
        SaveSettings();
        if (ReferenceEquals(Current, this))
            Current = null;
    }
}
