using System.Globalization;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using QRCoder;
using RemoteFlash.App.Services;

namespace RemoteFlash.App.ViewModels;

public sealed partial class SharingViewModel : ObservableObject, IDisposable
{
    internal SharingViewModel(MainViewModel main) => Main = main;

    public MainViewModel Main { get; }

    internal void StartMonitoring()
    {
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
                ConnectedClients = 0;
                _streaming = false;
            }
        });
    }

    public void Dispose()
    {
        ShareQr?.Dispose();
        ShareQr = null;
        Hosting.HostEvent -= OnHostEvent;
        Hosting.LogReceived -= OnHostLog;
        Hosting.Dispose();
    }

    private readonly List<string> _logLines = [];
    private readonly object _logLock = new();
    private bool _streaming;
    public HostManager Hosting { get; } = new();
    public bool CanShareHost => OperatingSystem.IsWindows() || OperatingSystem.IsLinux();

    // Host/share state.
    [ObservableProperty, NotifyPropertyChangedFor(nameof(LocalConnectionStatus))]
    private bool _shareRunning;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(LocalConnectionStatus))]
    private bool _clientConnected;
    [ObservableProperty, NotifyPropertyChangedFor(nameof(LocalConnectionStatus))]
    private int _connectedClients;
    [ObservableProperty] private string _sharePassword = "";
    [ObservableProperty] private string _hostDeviceId = "";
    [ObservableProperty] private string _hostFingerprint = "";
    [ObservableProperty, NotifyPropertyChangedFor(nameof(LocalConnectionStatus))]
    private string _hostStatus = "";
    [ObservableProperty] private string _hostLog = "";
    [ObservableProperty, NotifyPropertyChangedFor(nameof(LocalConnectionStatus))]
    private string _shareError = "";
    [ObservableProperty] private int _relayState;
    [ObservableProperty] private string _localAddresses = "";
    [ObservableProperty] private string _shareLink = "";
    [ObservableProperty] private Bitmap? _shareQr;

    // Host configuration. Port and monitor stay on the sharing side; the media
    // requirement (bitrate, fps, codec, chroma) belongs to each connected
    // client and is sent over SessionConfig, so it is not a host setting.
    [ObservableProperty] private string _hostPortText = "47800";
    [ObservableProperty] private string _hostMonitorText = "0";
    [ObservableProperty] private bool _hostAdaptive = true;
    [ObservableProperty] private bool _hostForceRelay;
    [ObservableProperty] private bool _tempPasswordDaily;
    [ObservableProperty] private string _permanentPassword = "";

    public string ShareAddress =>
        string.IsNullOrEmpty(LocalAddresses) ? "本机地址未知" : LocalAddresses;

    public ConnectionStatus LocalConnectionStatus => new(
        !ShareRunning ? "本机未共享"
            : ClientConnected ? (ConnectedClients > 1 ? $"已连接 {ConnectedClients} 个客户端" : "客户端已连接")
            : "本机共享",
        ShareError.Length > 0 ? ShareError
            : ClientConnected && (HostStatus == "客户端已连接" || HostStatus == $"已连接 {ConnectedClients} 个客户端")
                ? ""
                : HostStatus,
        ShareError.Length > 0 ? ConnectionPhase.Error :
        !ShareRunning ? ConnectionPhase.Idle :
        ClientConnected ? ConnectionPhase.Connected : ConnectionPhase.Pending);

    partial void OnShareRunningChanged(bool value)
    {
        if (!value)
        {
            ClientConnected = false;
            ConnectedClients = 0;
            _streaming = false;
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
        Main.Preferences.SaveSettings();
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

    internal void ReportStatus(string message) => HostStatus = message;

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
        if (Main.Preferences.RelayEnabled && !string.IsNullOrWhiteSpace(HostDeviceId))
            query.Add("device_id=" + Uri.EscapeDataString(HostDeviceId.Trim()));
        if (Main.Preferences.RelayEnabled)
            query.Add("relay=" + Uri.EscapeDataString(Main.Preferences.Relay));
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
        Main.Preferences.SaveSettings();
        if (ShareRunning)
        {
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
        if (Main.Preferences.RelayAddress.Trim().Length > 0 && !Main.Preferences.RelayEnabled)
        {
            error = "中继地址格式无效，请检查「设置 → 连接方式」";
            return false;
        }
        // Without a relay the host only accepts direct LAN connections; drop a
        // stale access key / forced-relay setting instead of failing or
        // forwarding a meaningless endpoint.
        var relay = Main.Preferences.RelayEnabled ? Main.Preferences.Relay : "";
        var relayKey = Main.Preferences.RelayEnabled ? Main.Preferences.RelayKey.Trim() : "";
        var forceRelay = Main.Preferences.RelayEnabled && HostForceRelay;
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
                    HostStatus = "正在连接中继......";
                    break;
                case "registered":
                    RelayState = 2;
                    HostStatus = "已连接中继";
                    break;
                case "unauthorized":
                    HostStatus = "中继拒绝了凭据：检查中继密钥或账号登录";
                    break;
                case "id-mismatch":
                    HostStatus = "设备 ID 已绑定到其他主机身份";
                    break;
                }
                break;
            case "clients":
                if (int.TryParse(value, out var count) && count >= 0)
                {
                    ConnectedClients = count;
                    ClientConnected = count > 0;
                    if (count == 0)
                    {
                        _streaming = false;
                        HostStatus = "等待客户端连接";
                    }
                    else
                    {
                        HostStatus = _streaming
                            ? count > 1 ? $"正在推流（{count} 个客户端）" : "正在推流"
                            : count > 1 ? $"已连接 {count} 个客户端" : "客户端已连接";
                    }
                }
                break;
            case "state":
                if (value == "listening")
                {
                    ConnectedClients = 0;
                    _streaming = false;
                    ClientConnected = false;
                }
                else if (value == "capturing")
                {
                    ClientConnected = false;
                }
                else if (value == "connected")
                {
                    ClientConnected = true;
                }
                else if (value == "streaming")
                {
                    _streaming = true;
                    ClientConnected = true;
                }
                HostStatus = value switch
                {
                    "capturing" => "正在初始化采集",
                    "listening" => "等待客户端连接",
                    "connected" => ConnectedClients > 1 ? $"已连接 {ConnectedClients} 个客户端" : "客户端已连接",
                    "streaming" => ConnectedClients > 1 ? $"正在推流（{ConnectedClients} 个客户端）" : "正在推流",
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
            ClientConnected = false;
            ConnectedClients = 0;
            _streaming = false;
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
            ClientConnected = false;
            ConnectedClients = 0;
            _streaming = false;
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

    internal static string GetLocalAddresses()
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
}
