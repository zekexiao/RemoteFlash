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

// Portable host owner: launches remoteflash_host.exe with the service protocol
// arguments, keeps it in a kill-on-close job, parses @event lines and restarts
// it with the same backoff as the Qt control center (1/2/4/8/16/30 s).
public sealed class HostManager : IDisposable
{
    private static readonly int[] Backoffs = [1, 2, 4, 8, 16, 30];

    private readonly object _gate = new();
    private readonly IntPtr _job;
    private Process? _process;
    private HostConfig? _config;
    private string _permanent = "";
    private bool _wanted;
    private bool _expectStop;
    private bool _disposed;
    private int _backoffIndex;
    private int _generation;

    public HostManager()
    {
        _job = CreateJob();
    }

    public event Action<bool>? RunningChanged;
    public event Action<string, string>? HostEvent; // event name, value
    public event Action<string>? LogReceived;

    public bool Running { get; private set; }
    public string? LastError { get; private set; }

    public string? ExecutablePath => ResolveExecutable();
    public bool Available => ExecutablePath is not null;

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
                         Path.Combine(dir.FullName, "remoteflash_host.exe"),
                         Path.Combine(dir.FullName, "build", "win-release", "bin", "remoteflash_host.exe"),
                         Path.Combine(dir.FullName, "bin", "remoteflash_host.exe"),
                         Path.Combine(dir.FullName, "host", "remoteflash_host.exe"),
                     })
            {
                if (File.Exists(candidate))
                    return Path.GetFullPath(candidate);
            }
        }
        return null;
    }

    // Starts or reconfigures. Returns false when the executable is missing or
    // could not be launched; details are in LastError.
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

            var running = _process is { HasExited: false };
            if (running && previous is not null && previous.SameHostArgs(config))
            {
                ApplyPermanentLocked();
                return true;
            }
            if (running)
                StopProcessLocked();
            return LaunchLocked();
        }
    }

    public void Stop()
    {
        lock (_gate)
        {
            _wanted = false;
            ++_generation;
            StopProcessLocked();
            SetRunning(false);
        }
    }

    public void RotatePassword()
    {
        WriteLineLocked("rotate");
    }

    public void SetPermanentPassword(string password)
    {
        lock (_gate)
        {
            _permanent = password ?? "";
            ApplyPermanentLocked();
        }
    }

    public void SetTempPasswordMode(int mode)
    {
        lock (_gate)
        {
            if (_config is not null)
                _config = _config with { TempPasswordMode = mode };
            WriteLineLocked(mode == 1 ? "tempmode daily" : "tempmode after-use");
        }
    }

    private bool SameArgs(HostConfig config) =>
        _config is not null && _config.SameHostArgs(config);

    private void ApplyPermanentLocked()
    {
        WriteLineLocked(_permanent.Length == 0 ? "permanent" : "permanent " + _permanent);
    }

    private bool LaunchLocked()
    {
        var exe = ResolveExecutable();
        if (exe is null || _config is null)
        {
            LastError = "未找到 remoteflash_host.exe";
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
        Add("--fps", _config.Fps.ToString());
        Add("--bitrate", _config.BitrateMbps.ToString());
        Add("--codec", _config.Codec);
        Add("--chroma", _config.Chroma);
        Add("--monitor", _config.Monitor.ToString());
        if (!_config.Adaptive)
            args.Add("--no-adaptive");
        if (!string.IsNullOrWhiteSpace(_config.Relay))
        {
            Add("--relay", _config.Relay);
            if (!string.IsNullOrWhiteSpace(_config.RelayKey))
                Add("--relay-key", _config.RelayKey);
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
            psi.Environment["APPDATA"] = stateRoot;

        try
        {
            var process = new Process { StartInfo = psi, EnableRaisingEvents = true };
            process.OutputDataReceived += (_, e) => OnLine(e.Data);
            process.ErrorDataReceived += (_, e) => OnLine(e.Data);
            process.Exited += (_, _) => OnProcessExited(process);
            process.Start();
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
            HostEvent?.Invoke("service", "starting");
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
        if (Running == running)
            return;
        Running = running;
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
        lock (_gate)
        {
            if (_disposed)
                return;
            _disposed = true;
            _wanted = false;
            ++_generation;
            StopProcessLocked();
        }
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

