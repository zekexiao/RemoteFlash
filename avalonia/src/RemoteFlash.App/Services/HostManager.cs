using System.Buffers.Binary;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace RemoteFlash.App.Services;

public sealed record HostConfig(
    int Port,
    int Fps,
    int BitrateMbps,
    string Codec,
    string Chroma,
    int Monitor,
    bool Adaptive,
    string Relay,
    string RelayKey,
    bool ForceRelay,
    int TempPasswordMode)
{
    public bool SameHostArgs(HostConfig other) =>
        Port == other.Port && Fps == other.Fps && BitrateMbps == other.BitrateMbps && Codec == other.Codec &&
        Chroma == other.Chroma && Monitor == other.Monitor && Adaptive == other.Adaptive && Relay == other.Relay &&
        RelayKey == other.RelayKey && ForceRelay == other.ForceRelay &&
        TempPasswordMode == other.TempPasswordMode;
}

public enum HostMode
{
    Portable,
    Service,
}

// The host state directory owns the enrollment: account.id, account.cert and
// account.refresh. The control center reads this snapshot instead of keeping a
// second copy in control.json, so resetting the host cannot leave the UI
// claiming a registration that no longer exists.
public sealed record HostEnrollmentStatus(string DeviceId, long CertExpiresAt, string RefreshToken)
{
    public static HostEnrollmentStatus None { get; } = new("", 0, "");
    public bool Enrolled => DeviceId.Length == 9;
}

// Owns the shared host. When RemoteFlash is installed as a Windows service the
// control center drives that service over its named pipe, so the host runs as
// SYSTEM in the active console session (lock screen, UAC, fast user switching).
// Otherwise it launches remoteflash_host.exe as a portable child. Both modes
// surface the same events and log lines; only the transport differs.
//
// Starting the SYSTEM host is privileged. The service rejects a non-elevated
// "start" with "@event service error elevation-required"; this class then runs
// the same executable as an elevated helper, which reconnects and re-sends the
// start line. The normal connection stays open, so the host remains wanted
// after the helper exits.
public sealed class HostManager : IDisposable
{
    private static readonly int[] Backoffs = [1, 2, 4, 8, 16, 30];
    private const int ServiceConnectTimeoutMs = 600;
    private const int ServiceConnectAttempts = 5;

    private readonly object _gate = new();
    private readonly IntPtr _job;
    private Process? _process;
    private ServicePipe? _service;
    private HostConfig? _config;
    private string _permanent = "";
    private bool _wanted;
    private bool _expectStop;
    private bool _disposed;
    private volatile bool _running;
    private int _backoffIndex;
    private int _generation;
    private HostMode _mode = HostMode.Portable;

    // Service connection identity. Detach/stop increments it so a late
    // Closed callback from an old pipe cannot tear down the replacement.
    private long _serviceConnectionId;
    private int _reconnectToken;
    private bool _serviceReconnectPending;
    private bool _elevationPending;

    public HostManager()
    {
        // Linux needs no job object: the host exits when its stdin pipe closes.
        if (OperatingSystem.IsWindows())
            _job = CreateJob();
    }

    public event Action<bool>? RunningChanged;
    public event Action<string, string>? HostEvent; // event name, value
    public event Action<string>? LogReceived;

    public bool Running => _running;
    public string? LastError { get; private set; }

    public string? ExecutablePath => ResolveExecutable();
    public bool Available => ExecutablePath is not null || ServiceInstalled;

    public static bool ServiceInstalled => OperatingSystem.IsWindows() && WindowsServiceInfo.IsInstalled();
    public static bool ServiceRunning => OperatingSystem.IsWindows() && WindowsServiceInfo.IsRunning();

    public HostMode Mode
    {
        get
        {
            lock (_gate)
                return _mode;
        }
    }

    public bool IsServiceMode => Mode == HostMode.Service;

    public static string ExecutableName => OperatingSystem.IsWindows() ? "remoteflash_host.exe" : "remoteflash_host";

    public static string? ResolveExecutable()
    {
        var overridePath = Environment.GetEnvironmentVariable("REMOTEFLASH_HOST_EXE");
        if (!string.IsNullOrEmpty(overridePath) && File.Exists(overridePath))
            return Path.GetFullPath(overridePath);

        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        for (var i = 0; i < 8 && dir is not null; ++i, dir = dir.Parent)
        {
            foreach (var candidate in new[]
                     {
                         Path.Combine(dir.FullName, ExecutableName),
                         Path.Combine(dir.FullName, "build", OperatingSystem.IsWindows() ? "win-release" : "linux-release",
                                      "bin", ExecutableName),
                         Path.Combine(dir.FullName, "bin", ExecutableName),
                         Path.Combine(dir.FullName, "host", ExecutableName),
                     })
            {
                if (File.Exists(candidate))
                    return Path.GetFullPath(candidate);
            }
        }
        return null;
    }

    // Starts or reconfigures. Returns false when neither the service nor the
    // portable executable can be used; details are in LastError.
    public bool Start(HostConfig config, string permanentPassword)
    {
        lock (_gate)
        {
            if (_disposed)
                return false;
            var previous = _config;
            _config = config;
            _permanent = permanentPassword ?? "";
            _wanted = true;
            _backoffIndex = 0;
            _expectStop = false;
            LastError = null;

            if (_service is not null || (_process is null && OperatingSystem.IsWindows()))
            {
                if (_process is not null)
                    StopProcessLocked();
                if (TryUseServiceLocked())
                    return true;
                _mode = HostMode.Portable;
            }

            return StartPortableLocked(config, previous);
        }
    }

    private bool StartPortableLocked(HostConfig config, HostConfig? previous)
    {
        var running = _process is { HasExited: false };
        if (running && previous is not null && previous.SameHostArgs(config))
        {
            ApplyPermanentLocked();
            SetRunning(true);
            return true;
        }
        if (running)
            StopProcessLocked();
        return LaunchLocked();
    }

    public void Stop()
    {
        ServicePipe? service;
        lock (_gate)
        {
            _wanted = false;
            ++_generation;
            ++_reconnectToken;
            _serviceReconnectPending = false;
            _expectStop = true;
            service = _service;
            _service = null;
            ++_serviceConnectionId;
            StopProcessLocked();
        }
        if (service is not null)
        {
            service.TryWriteLine("stop");
            service.Dispose();
        }
        SetRunning(false);
        LastError = null;
    }

    public void RotatePassword()
    {
        if (TryServiceCommand("rotate"))
            return;
        lock (_gate)
            WriteLineLocked("rotate");
    }

    public void SetPermanentPassword(string password)
    {
        password ??= "";
        lock (_gate)
            _permanent = password;

        if (TryServiceCommand(password.Length == 0 ? "permanent" : "permanent " + password))
            return;

        lock (_gate)
            ApplyPermanentLocked();
    }

    public void SetTempPasswordMode(int mode)
    {
        if (TryServiceCommand(mode == 1 ? "tempmode daily" : "tempmode after-use"))
            return;

        lock (_gate)
        {
            if (_config is not null)
                _config = _config with { TempPasswordMode = mode };
            WriteLineLocked(mode == 1 ? "tempmode daily" : "tempmode after-use");
        }
    }

    private bool TryServiceCommand(string line)
    {
        ServicePipe? service;
        lock (_gate)
            service = _service;
        return service is not null && service.TryWriteLine(line);
    }

    // ------------------------------------------------------------------
    // Host-side account enrollment (account.cert / account.id)
    // ------------------------------------------------------------------

    // State directory used by a portable host. The service owns a machine-wide
    // directory instead and is driven through the pipe.
    public static string PortableStateDirectory
    {
        get
        {
            var root = Environment.GetEnvironmentVariable("REMOTEFLASH_HOST_APPDATA");
            if (string.IsNullOrEmpty(root))
                root = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
            if (string.IsNullOrEmpty(root))
                root = Path.GetTempPath();
            return Path.Combine(root, "remoteflash");
        }
    }

    // Returns the host ed25519 public key (32 bytes), or null with LastError.
    public async Task<byte[]?> ReadHostPublicKeyAsync()
    {
        if (UseServiceForAccount())
        {
            var result = await RunServiceAccountCommandAsync(
                "account-pubkey",
                value => value.StartsWith("account-pubkey ", StringComparison.Ordinal) ||
                         value.StartsWith("error ", StringComparison.Ordinal),
                TimeSpan.FromSeconds(5)).ConfigureAwait(false);
            if (result is not null)
            {
                if (!result.StartsWith("account-pubkey ", StringComparison.Ordinal))
                {
                    LastError = result[6..];
                    return null;
                }
                try
                {
                    var key = Convert.FromBase64String(result["account-pubkey ".Length..]);
                    if (key.Length == 32)
                        return key;
                }
                catch (FormatException)
                {
                }
                LastError = Strings.InvalidHostPublicKey;
                return null;
            }
            if (!PortableAccountFallbackAllowed())
            {
                LastError = Strings.CannotReadServiceState;
                return null;
            }
        }

        return ReadPortablePublicKey();
    }

    public async Task<bool> WriteAccountCertificateAsync(byte[] cert, string deviceId, string refreshToken)
    {
        if (cert.Length != 140 || deviceId.Length != 9 || !deviceId.All(char.IsAsciiDigit) ||
            !ValidRefreshToken(refreshToken))
        {
            LastError = Strings.InvalidEnrollmentCredentials;
            return false;
        }

        if (UseServiceForAccount())
        {
            var result = await RunServiceAccountCommandAsync(
                $"account-cert {Convert.ToBase64String(cert)} {deviceId} {refreshToken}",
                value => value == "account-cert ok" || value.StartsWith("error ", StringComparison.Ordinal),
                TimeSpan.FromSeconds(5)).ConfigureAwait(false);
            if (result is not null)
            {
                if (result == "account-cert ok")
                    return true;
                LastError = result[6..];
                return false;
            }
            if (!PortableAccountFallbackAllowed())
            {
                LastError = Strings.CannotWriteServiceState;
                return false;
            }
        }

        return WritePortableAccountCertificate(cert, deviceId, refreshToken);
    }

    // Reads account.id/account.cert/account.refresh from whichever state
    // directory owns the host. LastError is set only when the state could not
    // be read; an absent enrollment is a valid None snapshot.
    public async Task<HostEnrollmentStatus> ReadAccountStatusAsync()
    {
        if (UseServiceForAccount())
        {
            var result = await RunServiceAccountCommandAsync(
                "account-status",
                value => value.StartsWith("account-status ", StringComparison.Ordinal) ||
                         value.StartsWith("error ", StringComparison.Ordinal),
                TimeSpan.FromSeconds(5)).ConfigureAwait(false);
            if (result is not null)
            {
                if (!result.StartsWith("account-status ", StringComparison.Ordinal))
                {
                    LastError = result[6..];
                    return HostEnrollmentStatus.None;
                }
                var parts = result["account-status ".Length..].Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length != 3)
                {
                    LastError = Strings.InvalidEnrollmentStatus;
                    return HostEnrollmentStatus.None;
                }
                var deviceId = parts[0] == "-" ? "" : parts[0];
                var refresh = parts[2] == "-" ? "" : parts[2];
                _ = long.TryParse(parts[1], out var expires);
                LastError = null;
                return new HostEnrollmentStatus(deviceId, expires, refresh);
            }
            if (!PortableAccountFallbackAllowed())
            {
                LastError = Strings.CannotReadServiceState;
                return HostEnrollmentStatus.None;
            }
        }

        return ReadPortableAccountStatus();
    }

    public async Task<bool> ClearAccountCertificateAsync()
    {
        if (UseServiceForAccount())
        {
            var result = await RunServiceAccountCommandAsync(
                "account-clear",
                value => value == "account-clear ok" || value.StartsWith("error ", StringComparison.Ordinal),
                TimeSpan.FromSeconds(5)).ConfigureAwait(false);
            if (result is not null)
            {
                if (result == "account-clear ok")
                    return true;
                LastError = result[6..];
                return false;
            }
            if (!PortableAccountFallbackAllowed())
            {
                LastError = Strings.CannotWriteServiceState;
                return false;
            }
        }

        return ClearPortableAccountCertificate();
    }

    // Restarts the host so it reloads account.cert. Service mode asks the
    // service to stop/relaunch; portable mode stops and starts the child.
    public bool Restart()
    {
        lock (_gate)
        {
            if (_disposed || _config is null)
                return false;
            if (_service is { } service)
                return service.TryWriteLine("restart");
            if (_process is not null)
            {
                StopProcessLocked();
                return LaunchLocked();
            }
            return false;
        }
    }

    private bool UseServiceForAccount()
    {
        lock (_gate)
        {
            if (_service is not null)
                return true;
            if (_process is not null)
                return false;
        }
        return OperatingSystem.IsWindows() && ServiceInstalled;
    }

    // A portable host is the only safe target when no service owns the state
    // directory. If the service is installed but unreachable, writing
    // %APPDATA%\remoteflash would register a different host than the next
    // service start will use, so report the failure instead.
    private bool PortableAccountFallbackAllowed()
    {
        lock (_gate)
        {
            if (_service is not null)
                return false;
            if (_process is not null)
                return true;
        }
        return !(OperatingSystem.IsWindows() && ServiceInstalled);
    }

    private static async Task<string?> RunServiceAccountCommandAsync(
        string command,
        Func<string, bool> done,
        TimeSpan timeout)
    {
        if (!OperatingSystem.IsWindows())
            return null;

        var pipe = await Task.Run(ConnectService).ConfigureAwait(false);
        if (pipe is null)
            return null;

        using (pipe)
        {
            var completion = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
            pipe.LineReceived += line =>
            {
                if (!line.StartsWith("@event service ", StringComparison.Ordinal))
                    return;
                var value = line["@event service ".Length..];
                if (done(value))
                    completion.TrySetResult(value);
            };
            pipe.StartReading();
            if (!pipe.TryWriteLine(command))
                return null;
            var completed = await Task.WhenAny(completion.Task, Task.Delay(timeout)).ConfigureAwait(false);
            return completed == completion.Task ? await completion.Task.ConfigureAwait(false) : null;
        }
    }

    private byte[]? ReadPortablePublicKey()
    {
        var path = Path.Combine(PortableStateDirectory, "identity.key");
        try
        {
            var bytes = File.ReadAllBytes(path);
            if (bytes.Length != 96)
            {
                LastError = Strings.InvalidHostIdentityFileFormat;
                return null;
            }
            return bytes.AsSpan(0, 32).ToArray();
        }
        catch (FileNotFoundException)
        {
            LastError = Strings.MissingHostIdentity;
            return null;
        }
        catch (DirectoryNotFoundException)
        {
            LastError = Strings.MissingHostIdentity;
            return null;
        }
        catch (IOException error)
        {
            LastError = error.Message;
            return null;
        }
        catch (UnauthorizedAccessException error)
        {
            LastError = error.Message;
            return null;
        }
    }

    private bool WritePortableAccountCertificate(byte[] cert, string deviceId, string refreshToken)
    {
        try
        {
            var directory = PortableStateDirectory;
            Directory.CreateDirectory(directory);
            var certPath = Path.Combine(directory, "account.cert");
            var temp = certPath + ".tmp";
            File.WriteAllBytes(temp, cert);
            File.Move(temp, certPath, true);
            File.WriteAllText(Path.Combine(directory, "account.id"), deviceId, new UTF8Encoding(false));
            File.WriteAllText(Path.Combine(directory, "account.refresh"), refreshToken, new UTF8Encoding(false));
            LastError = null;
            return true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            LastError = error.Message;
            return false;
        }
    }

    private HostEnrollmentStatus ReadPortableAccountStatus()
    {
        try
        {
            var directory = PortableStateDirectory;
            var deviceId = ReadPortableText(Path.Combine(directory, "account.id"));
            var refresh = ReadPortableText(Path.Combine(directory, "account.refresh"));
            long expires = 0;
            var certPath = Path.Combine(directory, "account.cert");
            if (File.Exists(certPath))
            {
                var cert = File.ReadAllBytes(certPath);
                // relay_protocol.h: device id (9) + host key (32) + tenant (16) +
                // issued (8) + notAfter (8) after the type byte.
                if (cert.Length == 140)
                    expires = (long)BinaryPrimitives.ReadUInt64LittleEndian(cert.AsSpan(1 + 9 + 32 + 16 + 8));
            }
            LastError = null;
            return new HostEnrollmentStatus(deviceId, expires, ValidRefreshToken(refresh) ? refresh : "");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            LastError = error.Message;
            return HostEnrollmentStatus.None;
        }
    }

    private static string ReadPortableText(string path)
    {
        try
        {
            return File.Exists(path) ? File.ReadAllText(path).Trim() : "";
        }
        catch (IOException)
        {
            return "";
        }
        catch (UnauthorizedAccessException)
        {
            return "";
        }
    }

    private static bool ValidRefreshToken(string token) =>
        token.Length is > 0 and <= 128 &&
        token.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '_');

    private bool ClearPortableAccountCertificate()
    {
        try
        {
            var directory = PortableStateDirectory;
            File.Delete(Path.Combine(directory, "account.cert"));
            File.Delete(Path.Combine(directory, "account.id"));
            File.Delete(Path.Combine(directory, "account.refresh"));
            LastError = null;
            return true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            LastError = error.Message;
            return false;
        }
    }

    private bool TryUseServiceLocked()
    {
        var pipe = _service;
        if (pipe is null)
        {
            pipe = ConnectService();
            if (pipe is null)
                return false;
            AdoptServiceLocked(pipe);
        }

        if (!SendStartLocked(pipe))
        {
            DetachServiceLocked(pipe);
            return false;
        }

        _mode = HostMode.Service;
        _serviceReconnectPending = false;
        // The service persists the machine-DPAPI copy and forwards it to the
        // SYSTEM host over stdin. An empty value is left alone so a previously
        // configured permanent password is not cleared on every start.
        if (!string.IsNullOrEmpty(_permanent))
            pipe.TryWriteLine("permanent " + _permanent);
        return true;
    }

    private static ServicePipe? ConnectService()
    {
        var installed = ServiceInstalled;
        if (installed && !ServiceRunning)
        {
            var started = WindowsServiceInfo.TryStart();
            if (started)
            {
                // SCM reports SERVICE_START_PENDING as "running"; this loop
                // covers a service that is still transitioning to RUNNING.
                for (var i = 0; i < 10 && !ServiceRunning; ++i)
                    Thread.Sleep(100);
            }
            // A non-elevated caller cannot start the service. Do not spend the
            // retry budget on a pipe that will never appear; one attempt still
            // covers the SCM finishing an automatic start.
            if (!ServiceRunning)
                installed = false;
        }

        var attempts = installed ? ServiceConnectAttempts : 1;
        for (var i = 0; i < attempts; ++i)
        {
            var pipe = ServicePipe.TryConnect(installed ? 300 : ServiceConnectTimeoutMs);
            if (pipe is not null)
                return pipe;
            if (!installed)
                return null;
            Thread.Sleep(150);
        }
        return null;
    }

    private long AdoptServiceLocked(ServicePipe pipe)
    {
        var connectionId = ++_serviceConnectionId;
        _service = pipe;
        _mode = HostMode.Service;
        pipe.LineReceived += OnServiceLine;
        pipe.Closed += error => OnServiceClosed(connectionId, error);
        pipe.StartReading();
        return connectionId;
    }

    private void DetachServiceLocked(ServicePipe pipe)
    {
        ++_serviceConnectionId;
        if (ReferenceEquals(_service, pipe))
            _service = null;
        pipe.Dispose();
    }

    private bool SendStartLocked(ServicePipe pipe)
    {
        if (_config is null)
            return false;
        var line = ServiceProtocol.SerializeStart(_config);
        if (line is null)
        {
            LastError = Strings.UnsupportedServiceArguments;
            return false;
        }
        return pipe.TryWriteLine(line);
    }

    private void OnServiceClosed(long connectionId, Exception? error)
    {
        ServicePipe? pipe;
        bool reconnect;
        int token;
        lock (_gate)
        {
            if (connectionId != _serviceConnectionId || _service is null)
                return;
            pipe = _service;
            _service = null;
            ++_serviceConnectionId;
            reconnect = _wanted && !_disposed;
            token = _reconnectToken;
            _serviceReconnectPending = reconnect;
        }

        pipe.Dispose();
        SetRunning(false);
        if (reconnect)
            _ = ReconnectServiceAsync(token);
    }

    private async Task ReconnectServiceAsync(int token)
    {
        while (true)
        {
            int delay;
            lock (_gate)
            {
                if (!ShouldReconnect(token))
                    return;
                delay = Backoffs[Math.Min(_backoffIndex, Backoffs.Length - 1)];
                _backoffIndex = Math.Min(_backoffIndex + 1, Backoffs.Length - 1);
            }

            await Task.Delay(TimeSpan.FromSeconds(delay)).ConfigureAwait(false);

            ServicePipe? pipe;
            lock (_gate)
            {
                if (!ShouldReconnect(token))
                    return;
                _serviceReconnectPending = false;
                pipe = ConnectService();
                if (pipe is null)
                {
                    _serviceReconnectPending = true;
                    continue;
                }
                AdoptServiceLocked(pipe);
            }

            bool sent;
            lock (_gate)
                sent = _service is not null && SendStartLocked(_service);

            if (!sent)
            {
                lock (_gate)
                {
                    if (_service is { } failed)
                        DetachServiceLocked(failed);
                    _serviceReconnectPending = true;
                }
                continue;
            }

            lock (_gate)
            {
                _backoffIndex = 0;
                _mode = HostMode.Service;
                if (!string.IsNullOrEmpty(_permanent) && _service is { } active)
                    active.TryWriteLine("permanent " + _permanent);
            }
            return;
        }
    }

    private bool ShouldReconnect(int token) =>
        !_disposed && _wanted && token == _reconnectToken && _serviceReconnectPending;

    private void OnServiceLine(string line)
    {
        if (line.Length == 0)
            return;

        if (line.StartsWith("@event ", StringComparison.Ordinal))
        {
            var body = line[7..];
            var split = body.IndexOf(' ');
            var name = split < 0 ? body : body[..split];
            var value = split < 0 ? "" : body[(split + 1)..];
            HandleServiceEvent(name, value);
            return;
        }

        if (line.StartsWith("access password:", StringComparison.Ordinal))
            return;
        LogReceived?.Invoke(line);
    }

    private void HandleServiceEvent(string name, string value)
    {
        if (name != "service")
        {
            HostEvent?.Invoke(name, value);
            return;
        }

        switch (value)
        {
        case "starting":
        case "running":
        case "waiting-session":
            SetRunning(true);
            break;
        case "stopped":
            SetRunning(false);
            break;
        default:
            if (value.StartsWith("exited ", StringComparison.Ordinal) ||
                value.StartsWith("failed ", StringComparison.Ordinal))
            {
                if (value.StartsWith("failed ", StringComparison.Ordinal))
                    LastError = value[7..];
                SetRunning(false);
            }
            else if (value.StartsWith("error ", StringComparison.Ordinal))
            {
                var error = value[6..];
                LastError = error;
                if (string.Equals(error, "elevation-required", StringComparison.Ordinal))
                {
                    SetRunning(false);
                    lock (_gate)
                        BeginElevationLocked();
                }
            }
            break;
        }

        HostEvent?.Invoke("service", value);
    }

    private void BeginElevationLocked()
    {
        if (_elevationPending || _disposed || !OperatingSystem.IsWindows() || _config is not { } config)
            return;
        _elevationPending = true;
        _ = Task.Run(() => ElevateStartAsync(config));
    }

    private async Task ElevateStartAsync(HostConfig config)
    {
        string? startFile = null;
        string? resultFile = null;
        try
        {
            var directory = Path.Combine(Path.GetTempPath(), "remoteflash-elevate");
            Directory.CreateDirectory(directory);
            startFile = Path.Combine(directory, $"{Guid.NewGuid():N}.start");
            resultFile = startFile + ".result";
            var line = ServiceProtocol.SerializeStart(config);
            if (line is null)
            {
                LastError = Strings.UnsupportedServiceArguments;
                HostEvent?.Invoke("service", "error " + Strings.UnsupportedServiceArguments);
                return;
            }
            File.WriteAllText(startFile, line, new UTF8Encoding(false));

            var process = Process.Start(BuildElevationStartInfo(startFile, resultFile));
            if (process is null)
                throw new InvalidOperationException(Strings.CouldNotStartTheAdministratorHelper);

            using (process)
            {
                await process.WaitForExitAsync().ConfigureAwait(false);
                var result = File.Exists(resultFile)
                    ? File.ReadAllText(resultFile).Trim()
                    : process.ExitCode == 0 ? "ok" : "error " + Strings.Format(Strings.ElevationHelperExitCode, process.ExitCode);
                if (!result.StartsWith("ok", StringComparison.Ordinal))
                {
                    var message = result.StartsWith("error ", StringComparison.Ordinal) ? result[6..] : result;
                    message = message switch
                    {
                        ServiceProtocol.MissingStartParameters => Strings.MissingStartParameters,
                        ServiceProtocol.CannotConnectToBackgroundService => Strings.CannotConnectToBackgroundService,
                        ServiceProtocol.CannotSendStartCommand => Strings.CannotSendStartCommand,
                        _ => message,
                    };
                    LastError = message;
                    HostEvent?.Invoke("service", "error " + message);
                }
                else
                {
                    // The service's own "starting"/"running" events carry the
                    // real host state. Just clear the UAC error; a host that
                    // was already running produces no further event.
                    LastError = null;
                    HostEvent?.Invoke("service", "elevated");
                }
            }
        }
        catch (Win32Exception error) when (error.NativeErrorCode == 1223)
        {
            LastError = Strings.AdministratorApprovalWasCanceled;
            HostEvent?.Invoke("service", "error " + Strings.ElevationCanceledEvent);
        }
        catch (Exception error)
        {
            LastError = error.Message;
            HostEvent?.Invoke("service", "error " + error.Message);
        }
        finally
        {
            TryDelete(startFile);
            TryDelete(resultFile);
            lock (_gate)
                _elevationPending = false;
        }
    }

    private static ProcessStartInfo BuildElevationStartInfo(string startFile, string resultFile)
    {
        var processPath = Environment.ProcessPath;
        var isDotnet = processPath is not null &&
                       string.Equals(Path.GetFileNameWithoutExtension(processPath), "dotnet",
                           StringComparison.OrdinalIgnoreCase);
        // A native executable re-runs itself; under `dotnet app.dll` the managed
        // entry point is argv[0]. Assembly.Location is empty in single-file and
        // NativeAOT builds, so it cannot be used to find the client.
        var arguments = isDotnet
            ? $"{Quote(Environment.GetCommandLineArgs()[0])} " +
              $"{ServiceProtocol.ElevatedStartSwitch} {Quote(startFile)} {Quote(resultFile)}"
            : $"{ServiceProtocol.ElevatedStartSwitch} {Quote(startFile)} {Quote(resultFile)}";

        return new ProcessStartInfo
        {
            FileName = processPath ?? throw new InvalidOperationException(Strings.CouldNotDetermineTheProgramPath),
            Arguments = arguments,
            UseShellExecute = true,
            Verb = "runas",
            WindowStyle = ProcessWindowStyle.Hidden,
        };
    }

    private static string Quote(string value) => "\"" + value.Replace("\"", "\\\"") + "\"";

    private static void TryDelete(string? path)
    {
        if (string.IsNullOrEmpty(path))
            return;
        try
        {
            File.Delete(path);
        }
        catch (IOException)
        {
        }
        catch (UnauthorizedAccessException)
        {
        }
    }

    private void ApplyPermanentLocked() => WriteLineLocked(_permanent.Length == 0 ? "permanent" : "permanent " + _permanent);

    private bool LaunchLocked()
    {
        _mode = HostMode.Portable;
        var exe = ResolveExecutable();
        if (exe is null || _config is null)
        {
            LastError = ServiceInstalled
                ? Strings.ServiceAndPortableHostUnavailable
                : Strings.Format(Strings.ExecutableNotFound, ExecutableName);
            SetRunning(false);
            return false;
        }

        var args = new List<string>();
        void Add(string key, string value)
        {
            args.Add(key);
            args.Add(value);
        }

        Add("--port", _config.Port.ToString());
        if (_config.Fps > 0)
            Add("--fps", _config.Fps.ToString());
        if (_config.BitrateMbps > 0)
            Add("--bitrate", _config.BitrateMbps.ToString());
        if (_config.Codec != "auto")
            Add("--codec", _config.Codec);
        if (_config.Chroma != "auto")
            Add("--chroma", _config.Chroma);
        Add("--monitor", _config.Monitor.ToString());
        if (!_config.Adaptive)
            args.Add("--no-adaptive");
        if (!string.IsNullOrWhiteSpace(_config.Relay))
        {
            Add("--relay", _config.Relay);
            if (_config.ForceRelay)
                args.Add("--force-relay");
        }
        Add("--temp-password-mode", _config.TempPasswordMode == 1 ? "daily" : "after-use");

        var psi = new ProcessStartInfo
        {
            FileName = exe,
            WorkingDirectory = Path.GetDirectoryName(exe)!,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardInputEncoding = new UTF8Encoding(false),
            StandardOutputEncoding = new UTF8Encoding(false),
            StandardErrorEncoding = new UTF8Encoding(false),
        };
        foreach (var arg in args)
            psi.ArgumentList.Add(arg);

        // Match the per-user state location the portable control center uses;
        // the override keeps sandboxed runs away from an unwritable APPDATA.
        var stateRoot = Environment.GetEnvironmentVariable("REMOTEFLASH_HOST_APPDATA");
        if (!string.IsNullOrEmpty(stateRoot))
            psi.Environment[OperatingSystem.IsWindows() ? "APPDATA" : "XDG_CONFIG_HOME"] = stateRoot;

        // The relay access key is a deployment secret. Hand it to the host
        // through the environment instead of the command line, where any
        // process on the machine could read it; an inherited value must not
        // leak into a host that has no key configured.
        if (!string.IsNullOrWhiteSpace(_config.RelayKey))
            psi.Environment["REMOTEFLASH_HOST_RELAY_KEY"] = _config.RelayKey;
        else
            psi.Environment.Remove("REMOTEFLASH_HOST_RELAY_KEY");

        try
        {
            var process = new Process { StartInfo = psi, EnableRaisingEvents = true };
            process.OutputDataReceived += (_, e) => OnLine(e.Data);
            process.ErrorDataReceived += (_, e) => OnLine(e.Data);
            process.Exited += (_, _) => OnProcessExited(process);
            process.Start();
            HostEvent?.Invoke("service", "starting");
            process.BeginOutputReadLine();
            process.BeginErrorReadLine();
            _process = process;
            _expectStop = false;
            AssignToJob(process);
            LastError = null;
            SetRunning(true);
            HostEvent?.Invoke("service", "running");
            if (!string.IsNullOrEmpty(_permanent))
                WriteLineLocked("permanent " + _permanent);
            return true;
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
            SetRunning(false);
            HostEvent?.Invoke("service", "failed " + ex.Message);
            return false;
        }
    }

    private void StopProcessLocked()
    {
        var process = _process;
        _process = null;
        if (process is null)
            return;
        _expectStop = true;
        try
        {
            if (!process.HasExited)
            {
                try
                {
                    process.StandardInput.WriteLine("quit");
                    process.StandardInput.Flush();
                }
                catch (IOException)
                {
                }
                if (!process.WaitForExit(2000))
                    process.Kill(entireProcessTree: true);
            }
        }
        catch (InvalidOperationException)
        {
        }
        finally
        {
            process.Dispose();
        }
    }

    private void OnProcessExited(Process process)
    {
        int? code = null;
        try
        {
            if (process.HasExited)
                code = process.ExitCode;
        }
        catch (InvalidOperationException)
        {
        }

        int generation;
        bool restart;
        lock (_gate)
        {
            if (!ReferenceEquals(_process, process))
                return;
            _process = null;
            generation = _generation;
            restart = _wanted && !_expectStop && !_disposed;
            if (!restart)
            {
                SetRunning(false);
                if (!_wanted)
                    HostEvent?.Invoke("service", "stopped");
                return;
            }
            SetRunning(false);
            HostEvent?.Invoke("service", $"exited {code?.ToString() ?? "?"}");
        }

        if (restart)
            _ = RestartAfterBackoffAsync(generation);
    }

    private async Task RestartAfterBackoffAsync(int generation)
    {
        var delay = Backoffs[Math.Min(_backoffIndex, Backoffs.Length - 1)];
        _backoffIndex = Math.Min(_backoffIndex + 1, Backoffs.Length - 1);
        await Task.Delay(TimeSpan.FromSeconds(delay)).ConfigureAwait(false);
        lock (_gate)
        {
            if (_disposed || !_wanted || _process is not null || generation != _generation)
                return;
            LaunchLocked();
        }
    }

    private void OnLine(string? line)
    {
        if (string.IsNullOrEmpty(line))
            return;
        if (line.StartsWith("@event ", StringComparison.Ordinal))
        {
            var body = line[7..];
            var split = body.IndexOf(' ');
            var name = split < 0 ? body : body[..split];
            var value = split < 0 ? "" : body[(split + 1)..];
            HostEvent?.Invoke(name, value);
            return;
        }
        if (line.StartsWith("access password:", StringComparison.Ordinal))
            return;
        LogReceived?.Invoke(line);
    }

    private void WriteLineLocked(string line)
    {
        var process = _process;
        if (process is null || process.HasExited)
            return;
        try
        {
            process.StandardInput.WriteLine(line);
            process.StandardInput.Flush();
        }
        catch (IOException)
        {
        }
        catch (InvalidOperationException)
        {
        }
    }

    private void SetRunning(bool running)
    {
        lock (_gate)
        {
            if (_running == running)
                return;
            _running = running;
        }
        RunningChanged?.Invoke(running);
    }

    private static IntPtr CreateJob()
    {
        try
        {
            var job = CreateJobObject(IntPtr.Zero, null);
            if (job == IntPtr.Zero)
                return IntPtr.Zero;
            var info = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
            info.BasicLimitInformation.LimitFlags = 0x2000; // KILL_ON_JOB_CLOSE
            if (!SetInformationJobObject(job, 9, ref info, (uint)Marshal.SizeOf<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>()))
            {
                CloseHandle(job);
                return IntPtr.Zero;
            }
            return job;
        }
        catch (DllNotFoundException)
        {
            return IntPtr.Zero;
        }
    }

    private void AssignToJob(Process process)
    {
        if (_job == IntPtr.Zero)
            return;
        try
        {
            AssignProcessToJobObject(_job, process.Handle);
        }
        catch (Exception)
        {
            // A sandbox may already own the process; the stdin pipe still makes
            // the host exit when this process dies.
        }
    }

    public void Dispose()
    {
        ServicePipe? service;
        lock (_gate)
        {
            if (_disposed)
                return;
            _disposed = true;
            _wanted = false;
            ++_generation;
            ++_reconnectToken;
            _serviceReconnectPending = false;
            service = _service;
            _service = null;
            ++_serviceConnectionId;
            StopProcessLocked();
        }
        service?.Dispose();
        if (_job != IntPtr.Zero)
            CloseHandle(_job);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct JOBOBJECT_BASIC_LIMIT_INFORMATION
    {
        public long PerProcessUserTimeLimit;
        public long PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize;
        public UIntPtr MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass;
        public uint SchedulingClass;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IO_COUNTERS
    {
        public ulong ReadOperationCount;
        public ulong WriteOperationCount;
        public ulong OtherOperationCount;
        public ulong ReadTransferCount;
        public ulong WriteTransferCount;
        public ulong OtherTransferCount;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    {
        public JOBOBJECT_BASIC_LIMIT_INFORMATION BasicLimitInformation;
        public IO_COUNTERS IoInfo;
        public UIntPtr ProcessMemoryLimit;
        public UIntPtr JobMemoryLimit;
        public UIntPtr PeakProcessMemoryUsed;
        public UIntPtr PeakJobMemoryUsed;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr CreateJobObject(IntPtr securityAttributes, string? name);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetInformationJobObject(IntPtr job, int infoClass, ref JOBOBJECT_EXTENDED_LIMIT_INFORMATION info,
                                                       uint length);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr handle);
}
