using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using Avalonia;
using Avalonia.Styling;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using RemoteFlash.App.Services;
using RemoteFlash.Native;

namespace RemoteFlash.App.ViewModels;

public sealed partial class SettingsViewModel : ObservableObject
{
    internal SettingsViewModel(MainViewModel main)
    {
        Main = main;
        _account = new AccountApi(() => Main.Settings.AppProxy);
        _accountTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(15) };
        _accountTimer.Tick += async (_, _) => await RefreshAccountTicketAsync(notify: true);
    }

    public MainViewModel Main { get; }

    private readonly DispatcherTimer _accountTimer;
    private readonly AccountApi _account;
    private string _accountToken = "";
    private byte[]? _cachedTicket;
    private string _cachedTicketDevice = "";
    private long _cachedTicketExpiresAt;
    private HostEnrollmentStatus _hostEnrollment = HostEnrollmentStatus.None;
    private MasterCapabilities? _capabilities;
    private int _capabilityQuery;
    private bool _settingsLoaded;
    private AppLanguage _startupLanguage;
    public IReadOnlyList<string> LanguageOptions { get; } = [Strings.FollowSystem, "简体中文", "English"];
    [ObservableProperty] private int _selectedLanguage;
    [ObservableProperty] private bool _languageRestartRequired;

    partial void OnSelectedLanguageChanged(int value)
    {
        if (!_settingsLoaded || !Enum.IsDefined((AppLanguage)value))
            return;

        Main.Settings.Language = (AppLanguage)value;
        Main.Settings.Save();
        LanguageRestartRequired = (AppLanguage)value != _startupLanguage;
    }

    public bool ShowHostRegistration => Main.Sharing.CanShareHost && ShowAccountSection && AccountSignedIn;
    [ObservableProperty] private string _relayAddress = "";
    [ObservableProperty] private string _relayKey = "";
    [ObservableProperty] private string _relayLinkInput = "";
    [ObservableProperty] private string _relayLinkStatus = "";

    // Appearance: follow the system, or pin one variant. The app re-skins itself
    // from the theme dictionaries in App.axaml, so this only flips
    // Application.RequestedThemeVariant.
    public IReadOnlyList<string> AppearanceOptions { get; } = [Strings.FollowSystem, Strings.Light, Strings.Dark];
    [ObservableProperty] private int _selectedAppearance;

    public bool IsAppearanceSystem => SelectedAppearance == 0;
    public bool IsAppearanceLight => SelectedAppearance == 1;
    public bool IsAppearanceDark => SelectedAppearance == 2;

    partial void OnSelectedAppearanceChanged(int value)
    {
        var clamped = Math.Clamp(value, 0, 2);
        Main.Settings.Appearance = clamped;
        Main.Settings.Save();
        ApplyAppearance(clamped);
        OnPropertyChanged(nameof(IsAppearanceSystem));
        OnPropertyChanged(nameof(IsAppearanceLight));
        OnPropertyChanged(nameof(IsAppearanceDark));
    }

    internal static void ApplyAppearance(int value)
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

    // Account control plane.
    [ObservableProperty] private string _accountEmail = "";
    [ObservableProperty] private string _accountPassword = "";
    [ObservableProperty] private string _accountStatus = "";
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(AccountPlanLabel))]
    private string _accountPlan = "";
    public string AccountPlanLabel => AccountPlan switch
    {
        "free" => Strings.FreePlan,
        "pro" => Strings.ProPlan,
        _ => AccountPlan,
    };
    [ObservableProperty] private bool _accountBusy;
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(ShowHostRegistration), nameof(ShowAccountDevices))]
    private bool _accountSignedIn;
    [ObservableProperty] private bool _rememberPasswords = true;
    [ObservableProperty] private string _accountHostName = Environment.MachineName;
    [ObservableProperty] private string _accountHostRegistrationText = Strings.ReadingDeviceEnrollmentStatus;
    [ObservableProperty] private bool _accountHostBusy;
    [ObservableProperty] private string _relayProbeText = "";
    [ObservableProperty] private bool _relayProbeBusy;

    // RelayAddress is the only relay setting. Device-ID connections use it for
    // discovery; the account control plane is served by the same master, so
    // AccountServer is derived instead of stored (loopback dev uses the admin
    // port from docker-compose, everything else goes through HTTPS on 443).
    public string Relay => ControlSettings.NormalizeRelayAddress(RelayAddress);

    internal Uri? ResolveRelayProxy(HttpProxyOptions options)
    {
        if (!TryParseEndpoint(Relay, out var host, out var port) ||
            !Uri.TryCreate($"https://{(host.Contains(':') ? $"[{host}]" : host)}:{port}", UriKind.Absolute, out var master))
            throw new InvalidOperationException(Strings.InvalidMasterAddressFormat);
        return options.RelayProxy(master);
    }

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
        AccountServer.Length == 0 ? Strings.AccountServerFromRelay : Strings.Format(Strings.AccountServerAddress, AccountServer);

    public string RelayDisplay => Relay.Length == 0
        ? Strings.DirectIpModeHelp
        : Strings.Format(Strings.ViaRelay, Relay);

    // A relay (master) is what makes device IDs reachable. Whether the same
    // master also serves accounts or expects an access key is a server
    // capability (GET /v1/meta), not something the client infers from the
    // address. Direct IP connections never need any of this.
    public bool RelayEnabled =>
        Relay.Length > 0 && RelayLinkFormat.Format(Relay, "").Length > 0;

    public bool CapabilityKnown => _capabilities is not null;
    public bool AccountCapability => _capabilities?.Account ?? false;
    public bool AccessKeyCapability => _capabilities?.AccessKey ?? false;
    public bool ShowAccountSection => RelayEnabled && (_capabilities is null || _capabilities.Account);
    public bool ShowRelayKey => RelayEnabled && (_capabilities is null || _capabilities.AccessKey);
    public bool ShowAccountDevices => ShowAccountSection && AccountSignedIn;
    public bool ShowForceRelay => Main.Sharing.CanShareHost && RelayEnabled;

    public string CapabilityText => !RelayEnabled
        ? Strings.NoRelayConfiguredLocalDirectIPOnly
        : _capabilities is null
            ? Strings.CheckingServerCapabilities
            : _capabilities.Account
                ? Strings.TheServerSupportsAccounts
                : _capabilities.AccessKey
                    ? Strings.TheServerUsesAnAccessKey
                    : Strings.TheServerDoesNotRestrictAccess;

    public string SettingsSubtitle => RelayEnabled
        ? Strings.SettingsWithRelay
        : Strings.SettingsWithoutRelay;

    // Password and device ID share one row on the share page; with no relay
    // the device ID card disappears and the password card takes the row.
    public int ShareInfoColumnSpan => RelayEnabled ? 1 : 3;

    partial void OnRelayAddressChanged(string value)
    {
        OnPropertyChanged(nameof(Relay));
        OnPropertyChanged(nameof(AccountServer));
        OnPropertyChanged(nameof(AccountServerDisplay));
        OnPropertyChanged(nameof(RelayDisplay));
        OnPropertyChanged(nameof(RelayEnabled));
        OnPropertyChanged(nameof(CapabilityText));
        OnPropertyChanged(nameof(SettingsSubtitle));
        Main.DeviceList.NotifyRelayChanged();
        OnPropertyChanged(nameof(ShareInfoColumnSpan));
        OnPropertyChanged(nameof(ShowForceRelay));
        NotifyCapabilityChanged();
        if (!RelayEnabled)
        {
            Main.DeviceList.NewDeviceByDeviceId = false;
            Main.RemoteSession.ConnectByDeviceId = false;
        }
        // An account token belongs to the master that issued it. Switching to a
        // different valid relay drops the local session before the next request
        // would fail with a confusing 401. Clearing the address keeps the token
        // cached but hides the account surfaces.
        if (_settingsLoaded && RelayEnabled && _accountToken.Length > 0 &&
            !string.Equals(Main.Settings.AccountServerAddress, AccountServer, StringComparison.OrdinalIgnoreCase))
        {
            _accountToken = "";
            _cachedTicket = null;
            _cachedTicketDevice = "";
            _cachedTicketExpiresAt = 0;
            AccountSignedIn = false;
            AccountPlan = "";
            Main.DeviceList.AccountDevices.Clear();
            AccountStatus = Strings.TheServerChangedSignInAgain;
            Main.Settings.AccountServerAddress = "";
        }
        // Rows that need a device ID are filtered out while the relay is off.
        Main.DeviceList.RefreshDeviceEntries();
        // A share link built before the relay was removed may embed a device
        // ID that can no longer be resolved.
        if (!RelayEnabled && Main.Sharing.ShareLink.Length > 0)
        {
            Main.Sharing.ShareLink = "";
            Main.Sharing.ShareQr?.Dispose();
            Main.Sharing.ShareQr = null;
        }
        if (RelayEnabled)
            _ = RefreshCapabilitiesAsync();
        else
            ApplyCapabilities(null);
    }

    private void NotifyCapabilityChanged()
    {
        OnPropertyChanged(nameof(CapabilityKnown));
        OnPropertyChanged(nameof(AccountCapability));
        OnPropertyChanged(nameof(AccessKeyCapability));
        OnPropertyChanged(nameof(CapabilityText));
        OnPropertyChanged(nameof(ShowAccountSection));
        OnPropertyChanged(nameof(ShowRelayKey));
        OnPropertyChanged(nameof(ShowAccountDevices));
        OnPropertyChanged(nameof(ShowHostRegistration));
    }

    internal void RefreshServerState()
    {
        RefreshProxyRoute();
        _ = RefreshHostEnrollmentAsync();
    }

    internal void RefreshProxyRoute()
    {
        if (RelayEnabled)
            _ = RefreshCapabilitiesAsync();
    }

    internal void StartAccountRefresh() => _accountTimer.Start();

    internal void StopAccountRefresh() => _accountTimer.Stop();

    private async Task RefreshCapabilitiesAsync()
    {
        var version = ++_capabilityQuery;
        // Typing an address raises this once per keystroke; only the last one
        // should reach the network.
        await Task.Delay(300);
        if (version != _capabilityQuery)
            return;
        var server = AccountServer;
        if (!RelayEnabled || server.Length == 0)
        {
            ApplyCapabilities(null);
            return;
        }
        // Treat the answer as unknown while the probe is in flight so an old
        // capability cannot hide the correct inputs after an address change.
        ApplyCapabilities(null);
        try
        {
            var capabilities = await _account.MetaAsync(server);
            await Dispatcher.UIThread.InvokeAsync(() =>
            {
                if (version == _capabilityQuery)
                    ApplyCapabilities(capabilities);
            });
        }
        catch (Exception)
        {
            await Dispatcher.UIThread.InvokeAsync(() =>
            {
                if (version != _capabilityQuery)
                    return;
                // An unreachable account listener is not a fatal relay error. Keep
                // both credential inputs visible so an access-key deployment that
                // does not publish /v1/meta still works.
                ApplyCapabilities(null);
            });
        }
    }

    private void ApplyCapabilities(MasterCapabilities? capabilities)
    {
        _capabilities = capabilities;
        NotifyCapabilityChanged();
        if (capabilities is { Account: false } && AccountSignedIn)
        {
            _accountToken = "";
            _cachedTicket = null;
            _cachedTicketDevice = "";
            _cachedTicketExpiresAt = 0;
            AccountSignedIn = false;
            AccountPlan = "";
            Main.DeviceList.AccountDevices.Clear();
            Main.Settings.AccountServerAddress = "";
            AccountStatus = Strings.ThisServerDoesNotSupportAccounts;
            SaveSettings();
        }
        Main.DeviceList.RefreshDeviceEntries();
    }

    // Pasting a relay link fills the address/key fields immediately.
    // It deliberately does not save or probe; the user still confirms through
    // the normal save path (login, connect or starting a share).
    partial void OnRelayLinkInputChanged(string value)
    {
        var text = value.Trim();
        // A bare hostname is also a valid address, but auto-applying every
        // keystroke while the user types one would keep overwriting the saved
        // address. Only fill automatically for a complete-looking string.
        var complete = text.StartsWith(RelayLinkFormat.UriPrefix, StringComparison.OrdinalIgnoreCase) ||
                       text.Contains('#') ||
                       text.Contains(':');
        if (complete && RelayLinkFormat.TryParse(text, out _, out _))
            ApplyRelayLink(text, report: false);
    }

    public string GetRelayLink() =>
        RelayLinkFormat.Format(Relay, RelayKey.Trim());

    public bool ApplyRelayLink(string text, bool report = true)
    {
        if (!RelayLinkFormat.TryParse(text, out var link, out var error))
        {
            if (report)
                RelayLinkStatus = error;
            return false;
        }

        RelayAddress = link.Address;
        RelayKey = link.Key;
        RelayLinkStatus = link.Key.Length == 0
            ? Strings.Format(Strings.RelayAddressFilled, link.Address)
            : Strings.Format(Strings.RelayAddressAndKeyFilled, link.Address);
        return true;
    }

    [RelayCommand]
    private void ApplyRelayLinkFromInput()
    {
        if (string.IsNullOrWhiteSpace(RelayLinkInput))
        {
            RelayLinkStatus = Strings.PasteTheRelayConnectionStringFirst;
            return;
        }
        ApplyRelayLink(RelayLinkInput);
    }

    internal void LoadSettingsIntoFields()
    {
        Main.Sharing.HostPortText = Main.Settings.HostPort.ToString(CultureInfo.InvariantCulture);
        Main.Sharing.HostMonitorText = Main.Settings.Monitor.ToString(CultureInfo.InvariantCulture);
        Main.Sharing.HostAdaptive = Main.Settings.Adaptive;
        RelayAddress = Main.Settings.RelayAddress;
        RelayKey = SecretStore.Unprotect(Main.Settings.RelayKeyBlob) ?? "";
        Main.Sharing.HostForceRelay = Main.Settings.ForceRelay;
        Main.Sharing.TempPasswordDaily = Main.Settings.TempPasswordMode == 1;
        Main.RemoteSession.Host = Main.Settings.ConnectHost;
        Main.RemoteSession.PortText = Main.Settings.ConnectPort;
        Main.RemoteSession.DeviceId = Main.Settings.ConnectDeviceId;
        Main.RemoteSession.ConnectByDeviceId = Main.Settings.ConnectByDeviceId && RelayEnabled &&
                            ConnectionTarget.ValidDeviceId(Main.Settings.ConnectDeviceId.Trim());
        Main.RemoteSession.ForceRelay = Main.Settings.ConnectForceRelay;
        RememberPasswords = Main.Settings.RememberPasswords;
        Main.RemoteSession.SelectedQuality = Math.Clamp(Main.Settings.DefaultQuality, 0, Main.RemoteSession.QualityOptions.Count - 1);
        SelectedAppearance = Math.Clamp(Main.Settings.Appearance, 0, AppearanceOptions.Count - 1);
        _startupLanguage = AppLocalization.Normalize(Main.Settings.Language);
        SelectedLanguage = (int)_startupLanguage;

        AccountEmail = Main.Settings.AccountEmail;
        AccountPlan = Main.Settings.AccountPlan;
        _accountToken = SecretStore.Unprotect(Main.Settings.AccountTokenBlob) ?? "";
        if (_accountToken.Length > 0 &&
            !string.Equals(Main.Settings.AccountServerAddress, AccountServer, StringComparison.OrdinalIgnoreCase))
        {
            _accountToken = "";
            _cachedTicket = null;
            _cachedTicketDevice = "";
            _cachedTicketExpiresAt = 0;
            Main.Settings.AccountServerAddress = "";
            AccountStatus = Strings.TheServerChangedSignInAgain;
        }
        AccountSignedIn = _accountToken.Length > 0;
        var ticketText = SecretStore.Unprotect(Main.Settings.AccountTicketBlob);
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
        _cachedTicketDevice = Main.Settings.AccountTicketDevice;
        _cachedTicketExpiresAt = Main.Settings.AccountTicketExpiresAt;
        AccountHostName = string.IsNullOrWhiteSpace(Main.Settings.AccountHostName)
            ? Environment.MachineName
            : Main.Settings.AccountHostName;
        UpdateAccountHostRegistrationText();
        if (AccountSignedIn)
            AccountStatus = AccountPlan.Length > 0
                ? Strings.Format(Strings.SignedInWithPlan, AccountEmail, AccountPlanLabel)
                : Strings.Format(Strings.SignedInAs, AccountEmail);
        _settingsLoaded = true;
    }

    private static string ProtectSetting(string plaintext, string existingBlob)
    {
        if (string.IsNullOrEmpty(plaintext))
            return "";
        return SecretStore.Protect(plaintext) ?? existingBlob;
    }

    internal void SaveSettings()
    {
        if (int.TryParse(Main.Sharing.HostPortText, out var port))
            Main.Settings.HostPort = port;
        if (int.TryParse(Main.Sharing.HostMonitorText, out var monitor))
            Main.Settings.Monitor = monitor;
        Main.Settings.Adaptive = Main.Sharing.HostAdaptive;
        Main.Settings.RelayAddress = RelayAddress.Trim();
        if (SecretStore.Available)
            Main.Settings.RelayKeyBlob = ProtectSetting(RelayKey.Trim(), Main.Settings.RelayKeyBlob);
        Main.Settings.ForceRelay = Main.Sharing.HostForceRelay;
        Main.Settings.TempPasswordMode = Main.Sharing.TempPasswordDaily ? 1 : 0;
        Main.Settings.ConnectHost = Main.RemoteSession.Host;
        Main.Settings.ConnectPort = Main.RemoteSession.PortText;
        Main.Settings.ConnectDeviceId = Main.RemoteSession.DeviceId;
        Main.Settings.ConnectByDeviceId = Main.RemoteSession.ConnectByDeviceId;
        Main.Settings.ConnectForceRelay = Main.RemoteSession.ForceRelay;
        Main.Settings.RememberPasswords = RememberPasswords;
        Main.Settings.DefaultQuality = Main.RemoteSession.SelectedQuality;

        Main.Settings.AccountEmail = AccountEmail.Trim();
        Main.Settings.AccountPlan = AccountPlan;
        // Without a protector the in-memory secrets cannot be re-encrypted, and
        // writing "" would destroy the still-valid ciphertext on disk. An empty
        // plaintext still clears its blob (logout, revoked account).
        if (SecretStore.Available)
        {
            Main.Settings.AccountTokenBlob = ProtectSetting(_accountToken, Main.Settings.AccountTokenBlob);
            if (_cachedTicket is { Length: > 0 })
            {
                // Keep the ticket blob and its metadata as one consistent
                // snapshot. If encryption fails, preserving the old blob but
                // writing the new device/expiry would make the next launch use
                // that old ticket for the wrong device.
                var ticketBlob = SecretStore.Protect(Convert.ToBase64String(_cachedTicket));
                if (ticketBlob is not null)
                {
                    Main.Settings.AccountTicketBlob = ticketBlob;
                    Main.Settings.AccountTicketDevice = _cachedTicketDevice;
                    Main.Settings.AccountTicketExpiresAt = _cachedTicketExpiresAt;
                }
            }
            else
            {
                Main.Settings.AccountTicketBlob = "";
                Main.Settings.AccountTicketDevice = "";
                Main.Settings.AccountTicketExpiresAt = 0;
            }
        }
        Main.Settings.AccountHostName = AccountHostName.Trim();

        Main.Settings.Devices = Main.DeviceList.Devices.ToList();
        Main.Settings.Recents = Main.DeviceList.Recents.ToList();
        Main.Settings.Save();
    }

    partial void OnRememberPasswordsChanged(bool value)
    {
        Main.Settings.RememberPasswords = value;
        if (!value)
        {
            Main.Settings.PasswordBlobs.Clear();
            Main.Settings.Save();
        }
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
            RelayProbeText = Strings.EnterTheMasterServerAddressFirst;
            return;
        }
        if (!TryParseEndpoint(text, out var host, out var port))
        {
            RelayProbeText = Strings.InvalidMasterAddressFormat;
            return;
        }

        RelayProbeBusy = true;
        RelayProbeText = Strings.Format(Strings.TestingRelayEndpoint, host, port);
        try
        {
            var addresses = await Dns.GetHostAddressesAsync(host);
            if (addresses.Length == 0)
            {
                RelayProbeText = Strings.CouldNotResolveTheRelayAddress;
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
                ? Strings.Format(Strings.RelayProbeTimeout, label, host, port)
                : Strings.Format(Strings.RelayProbeError, label, host, port, lastError?.Message ?? Strings.CannotConnect);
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

    private bool CachedTicketValid(string deviceId) =>
        _cachedTicket is { Length: > 0 } &&
        string.Equals(_cachedTicketDevice, deviceId, StringComparison.Ordinal) &&
        _cachedTicketExpiresAt > DateTimeOffset.UtcNow.ToUnixTimeSeconds() + 30;

    internal async Task<byte[]?> GetAccountTicketAsync(string deviceId, bool force)
    {
        if (!AccountSignedIn || _accountToken.Length == 0 || AccountServer.Trim().Length == 0 ||
            deviceId.Length != 9)
            return null;
        if (!force && CachedTicketValid(deviceId))
            return _cachedTicket;

        try
        {
            var ticket = await _account.TicketAsync(AccountServer, _accountToken, deviceId);
            _cachedTicket = ticket.Bytes;
            _cachedTicketDevice = deviceId;
            _cachedTicketExpiresAt = ticket.ExpiresAt;
            Main.RemoteSession.Session.SetAccountTicket(ticket.Bytes);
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
            AccountStatus = Strings.AccountExpired;
            Main.Settings.AccountServerAddress = "";
            SaveSettings();
            if (Main.RemoteSession.UsesAccountTicket)
            {
                Main.RemoteSession.Error = Strings.AccountExpiredSessionEnded;
                await Main.RemoteSession.CloseSessionAsync(true);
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
    internal async Task PrefetchTicketAsync(string deviceId)
    {
        if (!AccountSignedIn || deviceId.Length != 9 || CachedTicketValid(deviceId))
            return;
        await GetAccountTicketAsync(deviceId, false);
    }

    private async Task RefreshAccountTicketAsync(bool notify)
    {
        if (!Main.RemoteSession.UsesAccountTicket || Main.RemoteSession.ActiveProfile is not { } profile)
            return;
        if (!AccountSignedIn)
        {
            // The token was cleared by another account call; an account-ticket
            // session must not keep running without a refreshable ticket.
            Main.RemoteSession.Error = Strings.AccountExpiredSessionEnded;
            await Main.RemoteSession.CloseSessionAsync(true);
            return;
        }
        var now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        if (_cachedTicketExpiresAt > 0 && _cachedTicketExpiresAt - now > 300)
            return;
        var ticket = await GetAccountTicketAsync(profile.DeviceId, true);
        if (notify)
            AccountStatus = ticket is null ? Strings.SessionTicketRefreshFailed : Strings.SessionTicketRefreshed;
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
        Main.Settings.AccountServerAddress = "";
        SaveSettings();
        if (Main.RemoteSession.UsesAccountTicket)
        {
            Main.RemoteSession.Error = Strings.AccountExpiredSessionEnded;
            await Main.RemoteSession.CloseSessionAsync(true);
        }
    }

    [RelayCommand]
    private async Task LoginAccountAsync()
    {
        if (AccountBusy)
            return;
        AccountBusy = true;
        AccountStatus = Strings.SigningIn;
        try
        {
            var login = await _account.LoginAsync(AccountServer, AccountEmail, AccountPassword);
            _accountToken = login.Token;
            AccountEmail = login.Email;
            AccountPlan = login.Plan;
            AccountSignedIn = true;
            AccountStatus = Strings.Format(Strings.SignedInWithPlan, login.Email, AccountPlanLabel);
            Main.Settings.AccountServerAddress = AccountServer;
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
        AccountStatus = Strings.CreatingAccount;
        try
        {
            var login = await _account.SignupAsync(AccountServer, AccountEmail, AccountPassword);
            _accountToken = login.Token;
            AccountEmail = login.Email;
            AccountPlan = login.Plan;
            AccountSignedIn = true;
            AccountStatus = Strings.Format(Strings.AccountCreated, login.Email, AccountPlanLabel);
            Main.Settings.AccountServerAddress = AccountServer;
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
                await _account.LogoutAsync(AccountServer, _accountToken);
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
            Main.DeviceList.AccountDevices.Clear();
            AccountStatus = Strings.SignedOut;
            Main.Settings.AccountServerAddress = "";
            SaveSettings();
            if (Main.RemoteSession.UsesAccountTicket)
            {
                Main.RemoteSession.Error = Strings.SignedOutSessionEnded;
                await Main.RemoteSession.CloseSessionAsync(true);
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
            var devices = await _account.DevicesAsync(AccountServer, _accountToken);
            Main.DeviceList.AccountDevices.Clear();
            foreach (var device in devices)
                Main.DeviceList.AccountDevices.Add(device);
            AccountStatus = devices.Count == 0 ? Strings.TheAccountHasNoDevicesYet : Strings.Format(Strings.AccountDevicesRefreshed, devices.Count);
        }
        catch (AccountException error)
        {
            await HandleAccountAuthFailureAsync(error);
        }
    }

    private void UpdateAccountHostRegistrationText()
    {
        if (!_hostEnrollment.Enrolled)
        {
            AccountHostRegistrationText = Strings.ThisComputerIsNotEnrolled;
            return;
        }
        var expiry = _hostEnrollment.CertExpiresAt > 0
            ? DateTimeOffset.FromUnixTimeSeconds(_hostEnrollment.CertExpiresAt).LocalDateTime.ToString("g", CultureInfo.CurrentCulture)
            : Strings.Unknown;
        AccountHostRegistrationText = Strings.Format(Strings.CertificateExpiry, _hostEnrollment.DeviceId, expiry);
    }

    // The host state directory (portable user dir or the SYSTEM service state)
    // is the source of truth for enrollment; this only mirrors it into the UI.
    private async Task RefreshHostEnrollmentAsync()
    {
        if (!Main.Sharing.CanShareHost)
            return;
        var status = await Main.Sharing.Hosting.ReadAccountStatusAsync();
        var error = Main.Sharing.Hosting.LastError;
        await Dispatcher.UIThread.InvokeAsync(() =>
        {
            _hostEnrollment = status;
            UpdateAccountHostRegistrationText();
            if (!status.Enrolled && !string.IsNullOrEmpty(error))
                AccountHostRegistrationText = Strings.Format(Strings.ReadEnrollmentStatusFailed, error);
        });
    }

    [RelayCommand]
    private async Task RegisterHostAsync()
    {
        if (AccountHostBusy)
            return;
        AccountHostBusy = true;
        try
        {
            if (!AccountSignedIn || _accountToken.Length == 0)
            {
                AccountStatus = Strings.SignInToYourAccountFirst;
                return;
            }
            await RefreshHostEnrollmentAsync();
            if (_hostEnrollment.Enrolled)
            {
                AccountStatus = Strings.AlreadyEnrolled;
                return;
            }
            var name = AccountHostName.Trim();
            if (name.Length is 0 or > 64)
            {
                AccountStatus = Strings.DeviceNameLength;
                return;
            }
            AccountStatus = Strings.ReadingHostIdentity;
            var hostKey = await Main.Sharing.Hosting.ReadHostPublicKeyAsync();
            if (hostKey is null)
            {
                AccountStatus = Main.Sharing.Hosting.LastError ?? Strings.ReadHostIdentityStartSharing;
                return;
            }

            AccountStatus = Strings.CreatingDeviceEnrollmentCode;
            var enrollment = await _account.CreateEnrollmentAsync(AccountServer, _accountToken, name);
            AccountStatus = Strings.RequestingDeviceCertificate;
            var claim = await _account.ClaimAsync(AccountServer, enrollment.Code, hostKey, "");
            if (!await Main.Sharing.Hosting.WriteAccountCertificateAsync(claim.Cert, claim.DeviceId, claim.RefreshToken))
            {
                AccountStatus = Main.Sharing.Hosting.LastError ?? Strings.CouldNotWriteTheDeviceCertificate;
                return;
            }

            _hostEnrollment = new HostEnrollmentStatus(claim.DeviceId, claim.CertExpiresAt, claim.RefreshToken);
            SaveSettings();
            UpdateAccountHostRegistrationText();
            await RefreshAccountDevicesAsync();
            AccountStatus = Strings.Format(Strings.ComputerEnrolled, claim.DeviceId);
            if (Main.Sharing.ShareRunning)
            {
                Main.Sharing.HostStatus = Main.Sharing.Hosting.Restart()
                    ? Strings.CertificateUpdatedRestarting
                    : Strings.CertificateWrittenPending;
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
        AccountHostBusy = true;
        try
        {
            if (!AccountSignedIn)
            {
                AccountStatus = Strings.SignInToYourAccountFirst;
                return;
            }
            await RefreshHostEnrollmentAsync();
            if (!_hostEnrollment.Enrolled || _hostEnrollment.RefreshToken.Length == 0)
            {
                AccountStatus = Strings.MissingEnrollmentOrRefreshCredential;
                return;
            }
            var hostKey = await Main.Sharing.Hosting.ReadHostPublicKeyAsync();
            if (hostKey is null)
            {
                AccountStatus = Main.Sharing.Hosting.LastError ?? Strings.CouldNotReadTheHostIdentity;
                return;
            }

            AccountStatus = Strings.RefreshingDeviceCertificate;
            var refreshed = await _account.RefreshCertAsync(
                AccountServer, _hostEnrollment.DeviceId, _hostEnrollment.RefreshToken, hostKey);
            if (!await Main.Sharing.Hosting.WriteAccountCertificateAsync(
                    refreshed.Cert, refreshed.DeviceId, _hostEnrollment.RefreshToken))
            {
                AccountStatus = Main.Sharing.Hosting.LastError ?? Strings.CouldNotWriteTheDeviceCertificate;
                return;
            }

            _hostEnrollment = new HostEnrollmentStatus(
                refreshed.DeviceId, refreshed.CertExpiresAt, _hostEnrollment.RefreshToken);
            SaveSettings();
            UpdateAccountHostRegistrationText();
            AccountStatus = Strings.DeviceCertificateRefreshed;
            if (Main.Sharing.ShareRunning)
            {
                Main.Sharing.HostStatus = Main.Sharing.Hosting.Restart()
                    ? Strings.CertificateRefreshedRestarting
                    : Strings.CertificateRefreshedPending;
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
            await RefreshHostEnrollmentAsync();
            if (_hostEnrollment.Enrolled)
            {
                if (!AccountSignedIn || _accountToken.Length == 0)
                {
                    AccountStatus = Strings.SignInBeforeUnlinking;
                    return;
                }
                try
                {
                    AccountStatus = Strings.RemovingDeviceFromTheServer;
                    await _account.DeleteDeviceAsync(
                        AccountServer, _accountToken, _hostEnrollment.DeviceId);
                }
                catch (AccountException error)
                {
                    // 404 means the server record is already gone, so local
                    // cleanup can still complete. Anything else (auth or
                    // network) would leave an orphan, so stop instead.
                    if (error.Status != 404)
                    {
                        AccountStatus = error.Message;
                        return;
                    }
                }
            }

            if (!await Main.Sharing.Hosting.ClearAccountCertificateAsync())
            {
                AccountStatus = Main.Sharing.Hosting.LastError ?? Strings.CouldNotUnlinkTheAccount;
                return;
            }

            _hostEnrollment = HostEnrollmentStatus.None;
            SaveSettings();
            UpdateAccountHostRegistrationText();
            await RefreshAccountDevicesAsync();
            AccountStatus = Strings.ThisComputerHasBeenUnlinked;
            if (Main.Sharing.ShareRunning)
            {
                Main.Sharing.HostStatus = Main.Sharing.Hosting.Restart()
                    ? Strings.AccountUnlinkedRestarting
                    : Strings.AccountUnlinkedPending;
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
            AccountStatus = Strings.SignInToYourAccountFirst;
            Main.DeviceList.Notice = AccountStatus;
            return;
        }
        try
        {
            await _account.ShareDeviceAsync(AccountServer, _accountToken, device.DeviceId, email, permission);
            AccountStatus = Strings.Format(Strings.DeviceSharedWith, device.DeviceId, email);
        }
        catch (AccountException error)
        {
            await HandleAccountAuthFailureAsync(error);
        }
        Main.DeviceList.Notice = AccountStatus;
    }

    [RelayCommand]
    private void ClearKnownHosts()
    {
        try
        {
            var path = Path.Combine(SessionController.StateDirectory, "known_hosts");
            if (File.Exists(path))
                File.Delete(path);
            Main.RemoteSession.Status = Strings.TrustedFingerprintsCleared;
        }
        catch (IOException)
        {
            Main.RemoteSession.Status = Strings.CouldNotClearKnownHosts;
        }
        catch (UnauthorizedAccessException)
        {
            Main.RemoteSession.Status = Strings.CouldNotClearKnownHosts;
        }
    }

    [RelayCommand]
    private void ClearSavedPasswords()
    {
        Main.Settings.PasswordBlobs.Clear();
        SaveSettings();
        Main.RemoteSession.Status = Strings.AllSavedPasswordsCleared;
        Main.DeviceList.RefreshDeviceEntries();
    }
}
