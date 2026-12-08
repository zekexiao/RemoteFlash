using System.Globalization;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using RemoteFlash.App.Services;
using RemoteFlash.Native;

namespace RemoteFlash.App.ViewModels;

public sealed partial class SessionViewModel : ObservableObject
{
    internal SessionViewModel(MainViewModel main)
    {
        Main = main;
        _stateTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(200) };
        _stateTimer.Tick += (_, _) => PollState();
        _statsTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        _statsTimer.Tick += (_, _) => PollStats();
        _cursorTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(50) };
        _cursorTimer.Tick += (_, _) => PollCursor();
    }

    public MainViewModel Main { get; }


    private readonly DispatcherTimer _stateTimer;
    private readonly DispatcherTimer _statsTimer;
    private readonly DispatcherTimer _cursorTimer;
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
    private bool _accountTicketInUse;
    private DeviceConnectMode _pendingConnectMode = DeviceConnectMode.Control;
    private bool _pendingFileTransfer;

    internal bool UsesAccountTicket => InSession && _accountTicketInUse;
    internal bool CanCaptureKeyboard => InSession && SessionConnected && !WatchMode && !_closing;
    internal ConnectionProfile? ActiveProfile => _activeProfile;

    internal void SetConnectMode(DeviceConnectMode mode) => _pendingConnectMode = mode;

    internal void ResetConnectMode()
    {
        _pendingConnectMode = DeviceConnectMode.Control;
        _pendingFileTransfer = false;
    }

    internal void StopPolling()
    {
        _stateTimer.Stop();
        _statsTimer.Stop();
        _cursorTimer.Stop();
    }

    public SessionController Session { get; } = new();

    // Raised once a file-transfer connect reaches the host; the session page
    // owns the platform file picker, so the view model only asks for it.
    public event Action? SendFileRequested;

    public IReadOnlyList<string> QualityOptions { get; } = ["省流", "均衡", "原画", "精细", "极速"];
    public bool CanSendFile => true;

    // Test-only: accept the first-contact fingerprint without a human.
    public bool AutoAcceptFingerprint { get; internal set; }

    // Desktop decoders handle H.264, HEVC and 4:4:4. Android overrides this with
    // the MediaCodec capability mask before connecting.
    public int CodecCaps { get; set; } = 7;

    [ObservableProperty] private string _host = "127.0.0.1";
    [ObservableProperty] private string _portText = "47800";
    [ObservableProperty] private string _password = "";
    [ObservableProperty] private string _deviceId = "";
    [ObservableProperty] private bool _forceRelay;
    [ObservableProperty] private bool _inSession;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(ShowConnectionStatus))]
    private bool _isBusy;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(RemoteConnectionStatus))]
    private string _status = "未连接";
    [ObservableProperty, NotifyPropertyChangedFor(nameof(RemoteConnectionStatus)),
     NotifyPropertyChangedFor(nameof(ShowConnectionStatus))]
    private string _error = "";
    [ObservableProperty, NotifyPropertyChangedFor(nameof(RemoteConnectionStatus))]
    private string _latencyText = "";
    [ObservableProperty] private string _statsText = "";
    [ObservableProperty] private string _fileProgressText = "";
    [ObservableProperty, NotifyPropertyChangedFor(nameof(RemoteConnectionStatus))]
    private string _targetText = "";
    [ObservableProperty] private bool _promptVisible;
    [ObservableProperty] private string _promptTarget = "";
    [ObservableProperty] private string _promptFingerprint = "";

    public bool ShowConnectionStatus => IsBusy || Error.Length > 0;

    public ConnectionStatus RemoteConnectionStatus => new(
        TargetText.Length > 0 ? TargetText : "远端连接",
        Error.Length > 0 ? Error : SessionConnected && LatencyText.Length > 0
            ? $"{Status} · {LatencyText}" : Status,
        Error.Length > 0 ? ConnectionPhase.Error :
        SessionConnected ? ConnectionPhase.Connected : ConnectionPhase.Pending);

    partial void OnSessionConnectedChanged(bool value)
    {
        if (!value)
            LatencyText = "";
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

    public bool ShowMobileToolbar => Main.IsAndroid && !WatchMode;

    partial void OnWatchModeChanged(bool value)
    {
        OnPropertyChanged(nameof(ShowMobileToolbar));
        if (!value)
            return;
        Session.ReleaseAll();
        Session.SetKeyboardCapture(false);
    }

    // Quick-connect sheet target selector.
    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(ConnectByAddress))]
    private bool _connectByDeviceId;

    public bool ConnectByAddress
    {
        get => !ConnectByDeviceId;
        set
        {
            if (value)
                ConnectByDeviceId = false;
        }
    }

    [ObservableProperty, NotifyPropertyChangedFor(nameof(RemoteConnectionStatus))]
    private bool _sessionConnected;

    // Bitrate, fps, codec and chroma are client requirements: 0 / -1 mean "no
    // requirement" and the host resolves them against its hardware. 极速 uses
    // gray chroma so the encoder spends almost nothing on color.
    private static readonly (int BitrateMbps, int Fps, int Codec, int Chroma)[] QualityPresets =
        [(2, 30, -1, 0), (8, 60, -1, -1), (0, 0, -1, -1), (8, 60, -1, 1), (8, 60, -1, 2)];

    partial void OnSelectedQualityChanged(int value)
    {
        Main.Settings.DefaultQuality = Math.Clamp(value, 0, QualityPresets.Length - 1);
        if (InSession)
        {
            var preset = QualityPresets[Main.Settings.DefaultQuality];
            Session.SetConfig(preset.BitrateMbps, preset.Fps, preset.Codec, preset.Chroma);
        }
    }

    // ------------------------------------------------------------------
    // Client session
    // ------------------------------------------------------------------

    [RelayCommand]
    internal async Task ConnectAsync()
    {
        if (IsBusy || InSession)
            return;
        TargetText = "";
        Error = "";
        ConnectionTarget target;
        if (ConnectByDeviceId)
        {
            if (!Main.Preferences.RelayEnabled)
            {
                Error = "未配置中继，不能使用设备 ID；请改用 IP 直连";
                return;
            }
            var deviceId = DeviceId.Trim();
            if (!ConnectionTarget.ValidDeviceId(deviceId))
            {
                Error = "设备 ID 必须是 9 位数字";
                return;
            }
            target = ConnectionTarget.ForDeviceId(deviceId);
        }
        else
        {
            var host = Host.Trim();
            if (host.Length == 0)
            {
                Error = "请输入主机地址";
                return;
            }
            if (!int.TryParse(PortText, out var port) || port is < 1 or > 65535)
            {
                Error = "端口必须在 1–65535 之间";
                return;
            }
            target = ConnectionTarget.ForAddress(host, port);
        }
        if (Password.Length is < 4 or > 32)
        {
            Error = "密码需为 4–32 个字符";
            return;
        }

        TargetText = target.IsDeviceId ? $"设备 {target.DeviceId}" : $"{target.Host}:{target.Port}";
        IsBusy = true;
        Status = "正在启动...";
        byte[]? accountTicket = null;
        if (Main.Preferences.AccountSignedIn && target.IsDeviceId)
        {
            Status = "正在申请会话票据...";
            accountTicket = await Main.Preferences.GetAccountTicketAsync(target.DeviceId, false);
            if (accountTicket is null)
            {
                IsBusy = false;
                Status = "未连接";
                Error = "无法从账号服务器获取会话票据，请检查登录状态或网络";
                return;
            }
        }

        var appProxy = target.IsDeviceId ? Main.Settings.AppProxy : default;
        var useSystemProxy = appProxy.Enabled && string.IsNullOrWhiteSpace(appProxy.Address);
        Uri? relayProxy;
        try
        {
            relayProxy = appProxy.Enabled ? Main.Preferences.ResolveRelayProxy(appProxy) : null;
        }
        catch (InvalidOperationException ex)
        {
            IsBusy = false;
            Status = "未连接";
            Error = ex.Message;
            return;
        }

        var mode = _pendingConnectMode;
        _pendingConnectMode = DeviceConnectMode.Control;
        _pendingFileTransfer = mode == DeviceConnectMode.Files;

        var profile = new ConnectionProfile
        {
            Host = target.Host,
            Port = target.Port,
            Password = Password,
            Relay = target.IsDeviceId ? Main.Preferences.Relay : "",
            RelayKey = target.IsDeviceId ? Main.Preferences.RelayKey.Trim() : "",
            DeviceId = target.DeviceId,
            ForceRelay = target.IsDeviceId && ForceRelay,
            RelayTcpOnly = appProxy.Enabled,
            RelayProxy = useSystemProxy ? null : relayProxy,
            ResolveRelayProxy = useSystemProxy
                ? destination => appProxy.RelayProxy(new Uri($"https://{destination}"))
                : null,
            CodecCaps = CodecCaps,
            AccountTicket = accountTicket,
        };
        _activeProfile = profile;
        _reconnectAttempts = 0;
        _nextRestartUtc = DateTime.MaxValue;
        _dropDetectedUtc = DateTime.MinValue;
        _restartInFlight = false;
        _everConnected = false;
        Main.Preferences.SaveSettings();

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
        Status = "正在连接…";
        _connectStartedUtc = DateTime.UtcNow;
        _deadline = _connectStartedUtc.AddSeconds(25);
        Main.DeviceList.CachePassword(DevicesViewModel.TargetKey(profile), Password);
        Main.Preferences.SaveSettings();
        var preset = QualityPresets[Math.Clamp(SelectedQuality, 0, QualityPresets.Length - 1)];
        Session.SetConfig(preset.BitrateMbps, preset.Fps, preset.Codec, preset.Chroma);
        _stateTimer.Start();
        _statsTimer.Start();
        _cursorTimer.Start();
        if (_accountTicketInUse)
            Main.Preferences.StartAccountRefresh();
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
                    Main.DeviceList.RecordRecent(profile);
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
                var ticket = await Main.Preferences.GetAccountTicketAsync(profile.DeviceId, false);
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
                    RelayTcpOnly = profile.RelayTcpOnly,
                    RelayProxy = profile.RelayProxy,
                    ResolveRelayProxy = profile.ResolveRelayProxy,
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
        LatencyText = SessionConnected && s.RttMs >= 0 ? $"{rtt} ms" : "";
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

    internal async Task CloseSessionAsync(bool keepError)
    {
        if (_closing)
            return;
        _closing = true;
        // The disconnect confirmation belongs to the session, so whatever ends
        // it (the sheet button, a timeout or an auth failure) must take the
        // sheet down too; otherwise it stays over the device list.
        Main.DismissDisconnectConfirmation();
        StopPolling();
        Main.Preferences.StopAccountRefresh();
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
        // Leaving the session releases the video surface on the UI thread.
        // Stop the decoder first so it can finish presenting while that thread pumps messages.
        await Session.StopAsync();
        InSession = false;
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
}
