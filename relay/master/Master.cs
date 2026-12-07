// Discovery, rendezvous and liveness for the remoteflash relay. The data plane
// never passes through this process: hosts register their public endpoint,
// clients look a device id up, and both sides receive the forwarder address
// plus each other's UDP endpoint so they can punch through NAT directly.

using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;

namespace Remoteflash.Master;

public sealed class UdpRegistration
{
    public required IPEndPoint Endpoint { get; init; }
    public long LastSeenMs { get; set; }
    public required byte[] HostKey { get; init; }
    public required byte[] TenantId { get; init; }
    public ushort MaxBitrate { get; init; }
    public bool Account { get; init; }
}

public sealed class TcpRegistration
{
    public required TcpPeer Peer { get; init; }
    public required string Id { get; init; }
    public long LastSeenMs { get; set; }
    public required byte[] HostKey { get; init; }
    public required byte[] TenantId { get; init; }
    public ushort MaxBitrate { get; init; }
    public bool Account { get; init; }
}

public sealed class UdpForwarder
{
    public required IPEndPoint Endpoint { get; init; }
    public long LastSeenMs { get; set; }
}

public sealed class TcpForwarder
{
    public required TcpPeer Peer { get; init; }
    public required IPEndPoint Endpoint { get; init; }
    public long LastSeenMs { get; set; }
}

internal sealed class IpWindow
{
    public int Count;
    public long StartMs;
}

internal readonly record struct RegisterAuth(bool Account, byte[]? TenantId, ushort MaxBitrate);

public sealed class HostStatus
{
    public string Id { get; set; } = "";
    public string Endpoint { get; set; } = "";
    public long LastSeenSeconds { get; set; }
    public string Key { get; set; } = "";
    public bool Account { get; set; }
    public ushort MaxBitrateMbps { get; set; }
}

public sealed class ForwarderStatus
{
    public string Endpoint { get; set; } = "";
    public long LastSeenSeconds { get; set; }
}

public sealed class StatusResponse
{
    public long UptimeSeconds { get; set; }
    public ulong Pairs { get; set; }
    public int Bindings { get; set; }
    public List<HostStatus> HostsUdp { get; set; } = [];
    public List<HostStatus> HostsTcp { get; set; } = [];
    public List<ForwarderStatus> ForwardersUdp { get; set; } = [];
    public List<ForwarderStatus> ForwardersTcp { get; set; } = [];
    public bool AccountConfigured { get; set; }
}

public sealed class Master
{
    public const long RegistrationTtlMs = 35_000;
    public const long ForwarderTtlMs = 20_000;
    public const int MaxRegistrations = 4096;
    public const int MaxControlPerIp = 60;
    public const long ControlWindowMs = 1000;
    public const int MaxTcpRecords = 128;
    public const int MaxRequestProofs = 524_288;
    public const int RegisterProofSkewSeconds = 30;

    private readonly Config _config;
    private readonly object _mu = new();
    private readonly Dictionary<string, UdpRegistration> _hostsUdp = new(StringComparer.Ordinal);
    private readonly Dictionary<string, TcpRegistration> _hostsTcp = new(StringComparer.Ordinal);
    private readonly Dictionary<string, UdpForwarder> _fwdUdp = new(StringComparer.Ordinal);
    private readonly Dictionary<string, TcpForwarder> _fwdTcp = new(StringComparer.Ordinal);
    private readonly Dictionary<string, byte[]> _bindings = new(StringComparer.Ordinal);
    private readonly Dictionary<string, IpWindow> _controlByIp = new(StringComparer.Ordinal);
    private readonly Dictionary<string, ulong> _requestProofs = new(StringComparer.Ordinal);
    private readonly ConcurrentDictionary<TcpPeer, byte> _tcpPeers = new();
    private int _nextFwdUdp;
    private int _nextFwdTcp;
    private ulong _pairs;
    private readonly long _startedMs = Environment.TickCount64;

    private Socket? _udpSocket;
    private Socket? _probeSocket;
    private TcpListener? _tcpListener;
    private CancellationTokenSource? _shutdown;
    private Task? _sweeper;

    public Master(Config config)
    {
        _config = config;
    }

    public Config Config => _config;
    public Store? Store { get; set; }
    public AccountService? Account { get; set; }
    public AuditLog Audit { get; } = new();
    public LoginLimiter Logins { get; } = new();

    // -------------------------------------------------------------- lifecycle

    public void LoadBindings()
    {
        if (Store is null)
        {
            return;
        }
        Dictionary<string, byte[]> bindings = Store.LoadBindings();
        lock (_mu)
        {
            foreach (var (id, key) in bindings)
            {
                _bindings[id] = key;
            }
        }
        if (bindings.Count > 0)
        {
            Log.Info("loaded device id bindings", ("count", bindings.Count), ("database", Store.Path));
        }
    }

    public bool ForgetId(string id)
    {
        lock (_mu)
        {
            if (!_bindings.Remove(id))
            {
                return false;
            }
            PersistBindingLocked(id, null);
            return true;
        }
    }

    public Task StartAsync(CancellationToken cancellationToken)
    {
        _shutdown = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);

        var udpSocket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
        try
        {
            udpSocket.Bind(new IPEndPoint(IPAddress.Any, _config.Port));
        }
        catch (SocketException error)
        {
            udpSocket.Dispose();
            throw new InvalidOperationException($"bind UDP 0.0.0.0:{_config.Port}: {error.Message}", error);
        }
        _udpSocket = udpSocket;
        Log.Info($"remoteflash_master listening on UDP {_config.Port} (discovery only)");
        _ = Task.Run(() => RunUdpAsync(udpSocket, _shutdown.Token), CancellationToken.None);

        int probePort = _config.Port + 2;
        if (probePort <= 65535)
        {
            var probeSocket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
            try
            {
                probeSocket.Bind(new IPEndPoint(IPAddress.Any, probePort));
                _probeSocket = probeSocket;
                Log.Info($"nat probe socket listening on UDP {probePort}");
                _ = Task.Run(() => RunProbeAsync(probeSocket, _shutdown.Token), CancellationToken.None);
            }
            catch (SocketException error)
            {
                probeSocket.Dispose();
                Log.Warn("cannot bind NAT probe socket, probing degraded",
                    ("port", probePort), ("error", error.Message));
            }
        }

        try
        {
            var listener = new TcpListener(IPAddress.Any, _config.Port);
            listener.Start();
            _tcpListener = listener;
            Log.Info($"remoteflash_master listening on TCP {_config.Port} (registration/lookup)");
            _ = Task.Run(() => RunTcpAsync(listener, _shutdown.Token), CancellationToken.None);
        }
        catch (SocketException error)
        {
            Log.Warn("cannot listen on TCP, TCP rendezvous unavailable",
                ("port", _config.Port), ("error", error.Message));
        }

        _sweeper = Task.Run(() => RunSweeperAsync(_shutdown.Token), CancellationToken.None);
        return Task.CompletedTask;
    }

    public async Task StopAsync()
    {
        _shutdown?.Cancel();
        _udpSocket?.Dispose();
        _probeSocket?.Dispose();
        _tcpListener?.Stop();
        foreach (TcpPeer peer in _tcpPeers.Keys)
        {
            peer.Close();
        }
        if (_sweeper is not null)
        {
            try
            {
                await _sweeper.ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
            }
        }
    }

    // ------------------------------------------------------------ registrations

    private void PersistBindingLocked(string id, byte[]? key)
    {
        if (Store is null)
        {
            return;
        }
        try
        {
            if (key is null)
            {
                Store.DeleteBinding(id);
            }
            else
            {
                Store.SaveBinding(id, key);
            }
        }
        catch (Exception error)
        {
            Log.Error("cannot persist binding", ("id", id), ("error", error.Message));
        }
    }

    private (ReplyStatus Status, bool Ok) UpdateBinding(string id, byte[] hostKey, bool account)
    {
        lock (_mu)
        {
            if (!_bindings.TryGetValue(id, out byte[]? bound))
            {
                _bindings[id] = hostKey;
                PersistBindingLocked(id, hostKey);
                return (ReplyStatus.Ok, true);
            }
            if (bound.AsSpan().SequenceEqual(hostKey))
            {
                return (ReplyStatus.Ok, true);
            }
            if (!account)
            {
                return (ReplyStatus.IdMismatch, false);
            }
            _bindings[id] = hostKey;
            PersistBindingLocked(id, hostKey);
            return (ReplyStatus.Ok, true);
        }
    }

    private bool AllowControl(string ip)
    {
        long now = Environment.TickCount64;
        lock (_mu)
        {
            if (!_controlByIp.TryGetValue(ip, out IpWindow? entry) || now - entry.StartMs > ControlWindowMs)
            {
                _controlByIp[ip] = new IpWindow { Count = 1, StartMs = now };
                return true;
            }
            if (entry.Count >= MaxControlPerIp)
            {
                return false;
            }
            entry.Count++;
            return true;
        }
    }

    /// <summary>
    /// Round-robins over a sorted snapshot so every forwarder sees the same
    /// share of pairings regardless of dictionary iteration order. Callers hold
    /// <see cref="_mu"/>.
    /// </summary>
    private UdpForwarder? PickForwarderUdpLocked()
    {
        if (_fwdUdp.Count == 0)
        {
            return null;
        }
        List<string> keys = _fwdUdp.Keys.ToList();
        keys.Sort(StringComparer.Ordinal);
        UdpForwarder forwarder = _fwdUdp[keys[_nextFwdUdp % keys.Count]];
        _nextFwdUdp++;
        return forwarder;
    }

    private TcpForwarder? PickForwarderTcpLocked()
    {
        if (_fwdTcp.Count == 0)
        {
            return null;
        }
        List<string> keys = _fwdTcp.Keys.ToList();
        keys.Sort(StringComparer.Ordinal);
        TcpForwarder forwarder = _fwdTcp[keys[_nextFwdTcp % keys.Count]];
        _nextFwdTcp++;
        return forwarder;
    }

    private bool RememberRequest(ReadOnlySpan<byte> message, ulong expires)
    {
        string digest = Convert.ToHexString(SHA256.HashData(message));
        lock (_mu)
        {
            if (_requestProofs.ContainsKey(digest) || _requestProofs.Count >= MaxRequestProofs)
            {
                return false;
            }
            _requestProofs[digest] = expires;
            return true;
        }
    }

    private (RegisterAuth Auth, ReplyStatus Status, bool Ok) AuthorizeRegister(
        byte[] message, string id, ReadOnlySpan<byte> hostKey)
    {
        byte[] credential = message;
        if (_config.AccountPublicKey.Length > 0)
        {
            int accountRegisterSize = Wire.RegisterSize + Wire.AuthHeaderSize + Wire.DeviceCertSize;
            if (message.Length != accountRegisterSize + Wire.RegisterProofSize)
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            credential = message[..accountRegisterSize];
        }
        if (!Protocol.TryVerifyAuth(credential, Wire.RegisterSize, _config.AccessKey,
                _config.AccountPublicKey, out AuthInfo info))
        {
            return (default, ReplyStatus.Unauthorized, false);
        }

        if (_config.AccountPublicKey.Length > 0)
        {
            if (info.Mode != AuthMode.Account)
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            DeviceCertificate? cert = Protocol.DecodeDeviceCert(info.Payload);
            ulong now = Protocol.NowSeconds();
            if (cert is null || cert.DeviceId != id ||
                !cert.HostKey.AsSpan().SequenceEqual(hostKey) ||
                cert.IssuedAt > now + Wire.AuthTimestampSkewSeconds ||
                cert.NotAfter <= cert.IssuedAt || cert.NotAfter < now)
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            if (Account is not null && Account.RevokedCert(cert.DeviceId, cert.TenantId, cert.IssuedAt))
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            if (info.Timestamp < now - RegisterProofSkewSeconds ||
                info.Timestamp > now + RegisterProofSkewSeconds)
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            ReadOnlySpan<byte> unsigned = message.AsSpan(0, message.Length - Wire.SignatureSize);
            ReadOnlySpan<byte> signature = message.AsSpan(message.Length - Wire.SignatureSize);
            if (!Ed25519Ops.Verify(hostKey, unsigned, signature))
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            if (!RememberRequest(unsigned, info.Timestamp + RegisterProofSkewSeconds))
            {
                return (default, ReplyStatus.Discard, false);
            }
            return (new RegisterAuth(true, cert.TenantId, cert.MaxBitrate), ReplyStatus.Ok, true);
        }

        if (_config.AccessKey.Length > 0 && info.Mode != AuthMode.AccessKey)
        {
            return (default, ReplyStatus.Unauthorized, false);
        }
        if (info.Mode == AuthMode.AccessKey &&
            !RememberRequest(message, info.Timestamp + Wire.AuthTimestampSkewSeconds))
        {
            return (default, ReplyStatus.Discard, false);
        }
        return (default, ReplyStatus.Ok, true);
    }

    private (RegisterAuth Auth, ReplyStatus Status, bool Ok) AuthorizeLookup(byte[] message, string id)
    {
        if (!Protocol.TryVerifyAuth(message, Wire.LookupIdSize, _config.AccessKey,
                _config.AccountPublicKey, out AuthInfo info))
        {
            return (default, ReplyStatus.Unauthorized, false);
        }
        if (_config.AccountPublicKey.Length > 0)
        {
            if (info.Mode != AuthMode.Account)
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            SessionTicket? ticket = Protocol.DecodeSessionTicket(info.Payload);
            ulong now = Protocol.NowSeconds();
            if (ticket is null || ticket.DeviceId != id ||
                ticket.IssuedAt > now + Wire.AuthTimestampSkewSeconds ||
                ticket.NotAfter <= ticket.IssuedAt || ticket.NotAfter < now)
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            if (Account is not null &&
                Account.RevokedTicket(ticket.DeviceId, ticket.UserId, ticket.TenantId, ticket.IssuedAt))
            {
                return (default, ReplyStatus.Unauthorized, false);
            }
            return (new RegisterAuth(true, ticket.TenantId, ticket.MaxBitrate), ReplyStatus.Ok, true);
        }
        if (_config.AccessKey.Length > 0 && info.Mode != AuthMode.AccessKey)
        {
            return (default, ReplyStatus.Unauthorized, false);
        }
        if (info.Mode == AuthMode.AccessKey &&
            !RememberRequest(message, info.Timestamp + Wire.AuthTimestampSkewSeconds))
        {
            return (default, ReplyStatus.Discard, false);
        }
        return (default, ReplyStatus.Ok, true);
    }

    // --------------------------------------------------------------------- UDP

    private void SendUdp(Socket? socket, byte[] message, IPEndPoint? destination)
    {
        if (socket is null || destination is null)
        {
            return;
        }
        try
        {
            socket.SendTo(message, SocketFlags.None, destination);
        }
        catch (SocketException error)
        {
            Log.Warn("udp send failed", ("addr", destination), ("error", error.Message));
        }
        catch (ObjectDisposedException)
        {
        }
    }

    private async Task RunUdpAsync(Socket socket, CancellationToken cancellationToken)
    {
        var buffer = new byte[2048];
        EndPoint remote = new IPEndPoint(IPAddress.Any, 0);
        while (!cancellationToken.IsCancellationRequested)
        {
            try
            {
                SocketReceiveFromResult result = await socket.ReceiveFromAsync(
                    buffer, SocketFlags.None, remote, cancellationToken).ConfigureAwait(false);
                if (result.ReceivedBytes == 0)
                {
                    continue;
                }
                byte[] message = buffer.AsSpan(0, result.ReceivedBytes).ToArray();
                HandleUdp(message, (IPEndPoint)result.RemoteEndPoint);
            }
            catch (OperationCanceledException)
            {
                return;
            }
            catch (ObjectDisposedException)
            {
                return;
            }
            catch (SocketException error)
            {
                if (cancellationToken.IsCancellationRequested)
                {
                    return;
                }
                Log.Warn("udp read failed", ("error", error.Message));
            }
        }
    }

    private async Task RunProbeAsync(Socket socket, CancellationToken cancellationToken)
    {
        var buffer = new byte[2048];
        EndPoint remote = new IPEndPoint(IPAddress.Any, 0);
        while (!cancellationToken.IsCancellationRequested)
        {
            try
            {
                SocketReceiveFromResult result = await socket.ReceiveFromAsync(
                    buffer, SocketFlags.None, remote, cancellationToken).ConfigureAwait(false);
                if (result.ReceivedBytes < Wire.NatProbeSize || !Protocol.IsControl(buffer.AsSpan(0, result.ReceivedBytes)) ||
                    (MessageType)buffer[4] != MessageType.NatProbe)
                {
                    continue;
                }
                HandleNatProbe(buffer.AsSpan(0, result.ReceivedBytes).ToArray(),
                    (IPEndPoint)result.RemoteEndPoint, secondary: true);
            }
            catch (OperationCanceledException)
            {
                return;
            }
            catch (ObjectDisposedException)
            {
                return;
            }
            catch (SocketException error)
            {
                if (cancellationToken.IsCancellationRequested)
                {
                    return;
                }
                Log.Warn("probe udp read failed", ("error", error.Message));
            }
        }
    }

    private void HandleUdp(byte[] data, IPEndPoint from)
    {
        if (data.Length < Wire.HeaderSize || !Protocol.IsControl(data))
        {
            return;
        }
        if (!AllowControl(from.Address.ToString()))
        {
            return;
        }
        switch ((MessageType)data[4])
        {
            case MessageType.Register:
                HandleUdpRegister(data, from);
                break;
            case MessageType.LookupId:
                HandleUdpLookup(data, from);
                break;
            case MessageType.ForwarderHello:
                HandleUdpForwarderHello(data, from);
                break;
            case MessageType.NatProbe:
                HandleNatProbe(data, from, secondary: false);
                break;
        }
    }

    private void HandleUdpRegister(byte[] data, IPEndPoint from)
    {
        if (data.Length < Wire.RegisterSize)
        {
            return;
        }
        string id = Encoding.ASCII.GetString(data, 5, Wire.IdSize);
        if (!Protocol.ValidId(id))
        {
            return;
        }
        ReadOnlySpan<byte> hostKey = data.AsSpan(5 + Wire.IdSize, Wire.IdentityKeySize);
        (RegisterAuth auth, ReplyStatus status, bool ok) = AuthorizeRegister(data, id, hostKey);
        if (!ok)
        {
            if (status == ReplyStatus.Discard)
            {
                return;
            }
            SendUdp(_udpSocket, Protocol.WriteRegisterAck(status), from);
            Log.Info("udp registration rejected", ("id", id), ("remote", from));
            return;
        }
        byte[] key = hostKey.ToArray();
        (status, ok) = UpdateBinding(id, key, auth.Account);
        if (!ok)
        {
            SendUdp(_udpSocket, Protocol.WriteRegisterAck(status), from);
            Log.Info("udp registration identity key mismatch", ("id", id));
            return;
        }

        bool exists;
        bool collision = false;
        bool full = false;
        lock (_mu)
        {
            exists = _hostsUdp.TryGetValue(id, out UdpRegistration? existing);
            if (exists && existing!.Endpoint.ToString() != from.ToString() &&
                Environment.TickCount64 - existing.LastSeenMs < 10_000)
            {
                collision = true;
            }
            else if (!exists && _hostsUdp.Count >= MaxRegistrations)
            {
                full = true;
            }
            else
            {
                _hostsUdp[id] = new UdpRegistration
                {
                    Endpoint = from,
                    LastSeenMs = Environment.TickCount64,
                    HostKey = key,
                    TenantId = auth.TenantId ?? [],
                    MaxBitrate = auth.MaxBitrate,
                    Account = auth.Account,
                };
            }
        }
        if (collision)
        {
            SendUdp(_udpSocket, Protocol.WriteRegisterAck(ReplyStatus.IdCollision), from);
            return;
        }
        if (full)
        {
            Log.Info("udp registration table full", ("id", id));
            return;
        }
        if (!exists)
        {
            Log.Info("udp registered", ("id", id), ("remote", from));
        }
        SendUdp(_udpSocket, Protocol.WriteRegisterAck(ReplyStatus.Ok), from);
    }

    private void HandleUdpLookup(byte[] data, IPEndPoint from)
    {
        if (data.Length < Wire.LookupIdSize)
        {
            return;
        }
        string id = Encoding.ASCII.GetString(data, 5, Wire.IdSize);
        (_, ReplyStatus status, bool ok) = AuthorizeLookup(data, id);
        if (!ok)
        {
            if (status == ReplyStatus.Discard)
            {
                return;
            }
            SendUdp(_udpSocket, Protocol.WriteLookupReply(status), from);
            Log.Info("udp lookup rejected", ("id", id), ("remote", from));
            return;
        }

        IPEndPoint hostAddress = null!;
        byte[] hostKey = [];
        IPEndPoint forwarderAddress = null!;
        ReplyStatus? failure = null;
        lock (_mu)
        {
            if (!_hostsUdp.TryGetValue(id, out UdpRegistration? host) ||
                Environment.TickCount64 - host.LastSeenMs > RegistrationTtlMs)
            {
                failure = ReplyStatus.NotFound;
            }
            else
            {
                UdpForwarder? forwarder = PickForwarderUdpLocked();
                if (forwarder is null)
                {
                    failure = ReplyStatus.NoForwarder;
                }
                else
                {
                    hostAddress = host.Endpoint;
                    hostKey = host.HostKey;
                    forwarderAddress = forwarder.Endpoint;
                    _pairs++;
                }
            }
        }
        if (failure == ReplyStatus.NotFound)
        {
            SendUdp(_udpSocket, Protocol.WriteLookupReply(ReplyStatus.NotFound), from);
            Log.Info("udp lookup miss", ("id", id), ("remote", from));
            return;
        }
        if (failure == ReplyStatus.NoForwarder)
        {
            SendUdp(_udpSocket, Protocol.WriteLookupReply(ReplyStatus.NoForwarder), from);
            return;
        }

        byte[] token = RandomNumberGenerator.GetBytes(Wire.TokenSize);
        byte[]? mac = _config.TokenSecret.Length > 0 ? Protocol.TokenMac(token, _config.TokenSecret) : null;
        byte[] forwarderIp = forwarderAddress.Address.GetAddressBytes();
        if (forwarderIp.Length != 4)
        {
            Log.Warn("forwarder has no IPv4 address", ("endpoint", forwarderAddress));
            return;
        }
        byte[] forwarderPort = new byte[2];
        BinaryPrimitives.WriteUInt16BigEndian(forwarderPort, (ushort)forwarderAddress.Port);

        SendUdp(_udpSocket,
            Protocol.WriteLookupReplyOk(token, mac, forwarderIp, forwarderPort, hostKey), from);
        SendUdp(_udpSocket,
            Protocol.WritePairOffer(token, mac, forwarderIp, forwarderPort), hostAddress);

        SendPeerInfo(from, hostAddress);
        SendPeerInfo(hostAddress, from);
        Log.Info("udp paired", ("client", from), ("id", id), ("host", hostAddress), ("forwarder", forwarderAddress));
    }

    private void SendPeerInfo(IPEndPoint destination, IPEndPoint peer)
    {
        byte[] address = peer.Address.GetAddressBytes();
        if (address.Length != 4)
        {
            return;
        }
        byte[] port = new byte[2];
        BinaryPrimitives.WriteUInt16BigEndian(port, (ushort)peer.Port);
        SendUdp(_udpSocket, Protocol.WritePeerInfo(address, port), destination);
    }

    private void HandleUdpForwarderHello(byte[] data, IPEndPoint from)
    {
        if (data.Length < Wire.ForwarderHelloSize ||
            !Protocol.VerifyForwarderHello(data, _config.ForwarderSecret))
        {
            Log.Warn("rejected unauthenticated forwarder hello", ("remote", from));
            return;
        }
        if (!TryForwarderEndpoint(data, from.Address, out IPEndPoint? endpoint))
        {
            return;
        }
        string key = endpoint!.ToString();
        bool existed;
        lock (_mu)
        {
            existed = _fwdUdp.ContainsKey(key);
            _fwdUdp[key] = new UdpForwarder { Endpoint = endpoint, LastSeenMs = Environment.TickCount64 };
        }
        if (!existed)
        {
            Log.Info("udp forwarder joined", ("endpoint", key));
        }
    }

    private static bool TryForwarderEndpoint(byte[] data, IPAddress source, out IPEndPoint? endpoint)
    {
        endpoint = null;
        int port = BinaryPrimitives.ReadUInt16BigEndian(data.AsSpan(5, 2));
        IPAddress advertised = new(data.AsSpan(7, 4));
        if (advertised.Equals(IPAddress.Any))
        {
            advertised = source;
        }
        byte[] bytes = advertised.GetAddressBytes();
        if (bytes.Length != 4)
        {
            return false;
        }
        endpoint = new IPEndPoint(advertised, port);
        return true;
    }

    private void HandleNatProbe(byte[] data, IPEndPoint from, bool secondary)
    {
        if (data.Length < Wire.NatProbeSize)
        {
            return;
        }
        byte[] address = from.Address.GetAddressBytes();
        if (address.Length != 4)
        {
            return;
        }
        byte[] port = new byte[2];
        BinaryPrimitives.WriteUInt16BigEndian(port, (ushort)from.Port);
        byte[] reply = Protocol.WriteNatReply(data.AsSpan(5, 4), address, port);
        if (secondary)
        {
            SendUdp(_probeSocket, reply, from);
            return;
        }
        SendUdp(_udpSocket, reply, from);
        SendUdp(_probeSocket, reply, from);
    }

    // --------------------------------------------------------------------- TCP

    private sealed class TcpConnectionState
    {
        public long WindowStartMs = Environment.TickCount64;
        public int Records;
        public string RegisteredId = "";
    }

    private bool AllowTcpRecord(TcpConnectionState state)
    {
        long now = Environment.TickCount64;
        if (now - state.WindowStartMs > 1000)
        {
            state.WindowStartMs = now;
            state.Records = 0;
        }
        state.Records++;
        return state.Records <= MaxTcpRecords;
    }

    private async Task RunTcpAsync(TcpListener listener, CancellationToken cancellationToken)
    {
        while (!cancellationToken.IsCancellationRequested)
        {
            try
            {
                TcpClient client = await listener.AcceptTcpClientAsync(cancellationToken).ConfigureAwait(false);
                var peer = new TcpPeer(client);
                _tcpPeers[peer] = 0;
                _ = Task.Run(() => HandleTcpConnectionAsync(peer, cancellationToken), CancellationToken.None);
            }
            catch (OperationCanceledException)
            {
                return;
            }
            catch (ObjectDisposedException)
            {
                return;
            }
            catch (SocketException error)
            {
                if (cancellationToken.IsCancellationRequested)
                {
                    return;
                }
                Log.Warn("tcp accept failed", ("error", error.Message));
            }
        }
    }

    private async Task HandleTcpConnectionAsync(TcpPeer peer, CancellationToken cancellationToken)
    {
        var state = new TcpConnectionState();
        try
        {
            var header = new byte[2];
            var record = new byte[Wire.MaxRecordSize];
            while (!cancellationToken.IsCancellationRequested)
            {
                await peer.Stream.ReadExactlyAsync(header, cancellationToken).ConfigureAwait(false);
                int size = BinaryPrimitives.ReadUInt16LittleEndian(header);
                if (size == 0 || size > Wire.MaxRecordSize)
                {
                    return;
                }
                await peer.Stream.ReadExactlyAsync(record.AsMemory(0, size), cancellationToken).ConfigureAwait(false);
                if (!AllowTcpRecord(state))
                {
                    Log.Warn("tcp record flood on a control connection, closing");
                    return;
                }
                if (!Protocol.IsControl(record.AsSpan(0, size)))
                {
                    return;
                }
                byte[] message = record.AsSpan(0, size).ToArray();
                switch ((MessageType)message[4])
                {
                    case MessageType.Register:
                        await HandleTcpRegisterAsync(peer, state, message).ConfigureAwait(false);
                        break;
                    case MessageType.LookupId:
                        await HandleTcpLookupAsync(peer, message).ConfigureAwait(false);
                        break;
                    case MessageType.ForwarderHello:
                        await HandleTcpForwarderHelloAsync(peer, message).ConfigureAwait(false);
                        break;
                }
            }
        }
        catch (EndOfStreamException)
        {
        }
        catch (IOException)
        {
        }
        catch (OperationCanceledException)
        {
        }
        catch (ObjectDisposedException)
        {
        }
        catch (SocketException)
        {
        }
        finally
        {
            peer.Close();
            OnTcpClosed(peer);
            _tcpPeers.TryRemove(peer, out _);
        }
    }

    private async Task HandleTcpRegisterAsync(TcpPeer peer, TcpConnectionState state, byte[] data)
    {
        if (data.Length < Wire.RegisterSize)
        {
            return;
        }
        string id = Encoding.ASCII.GetString(data, 5, Wire.IdSize);
        if (!Protocol.ValidId(id))
        {
            return;
        }
        if (state.RegisteredId.Length > 0 && state.RegisteredId != id)
        {
            Log.Info("tcp connection attempted a second id, closing", ("id", id));
            peer.Close();
            return;
        }
        ReadOnlySpan<byte> hostKeySpan = data.AsSpan(5 + Wire.IdSize, Wire.IdentityKeySize);
        (RegisterAuth auth, ReplyStatus status, bool ok) = AuthorizeRegister(data, id, hostKeySpan);
        if (!ok)
        {
            if (status == ReplyStatus.Discard)
            {
                return;
            }
            await peer.WriteRecordAsync(Protocol.WriteRegisterAck(status)).ConfigureAwait(false);
            return;
        }
        byte[] key = hostKeySpan.ToArray();
        (status, ok) = UpdateBinding(id, key, auth.Account);
        if (!ok)
        {
            await peer.WriteRecordAsync(Protocol.WriteRegisterAck(status)).ConfigureAwait(false);
            return;
        }

        bool exists = false;
        bool collision = false;
        bool full = false;
        lock (_mu)
        {
            exists = _hostsTcp.TryGetValue(id, out TcpRegistration? existing);
            if (exists && existing!.Peer != peer &&
                Environment.TickCount64 - existing.LastSeenMs < 10_000)
            {
                collision = true;
            }
            else if (!exists && _hostsTcp.Count >= MaxRegistrations)
            {
                full = true;
            }
            else
            {
                _hostsTcp[id] = new TcpRegistration
                {
                    Peer = peer,
                    Id = id,
                    LastSeenMs = Environment.TickCount64,
                    HostKey = key,
                    TenantId = auth.TenantId ?? [],
                    MaxBitrate = auth.MaxBitrate,
                    Account = auth.Account,
                };
            }
        }
        if (collision)
        {
            await peer.WriteRecordAsync(
                Protocol.WriteRegisterAck(ReplyStatus.IdCollision)).ConfigureAwait(false);
            return;
        }
        if (full)
        {
            peer.Close();
            return;
        }
        state.RegisteredId = id;
        if (!exists)
        {
            Log.Info("tcp registered", ("id", id), ("remote", peer.RemoteEndPoint));
        }
        await peer.WriteRecordAsync(Protocol.WriteRegisterAck(ReplyStatus.Ok)).ConfigureAwait(false);
    }

    private async Task HandleTcpLookupAsync(TcpPeer peer, byte[] data)
    {
        if (data.Length < Wire.LookupIdSize)
        {
            return;
        }
        string id = Encoding.ASCII.GetString(data, 5, Wire.IdSize);
        (_, ReplyStatus status, bool ok) = AuthorizeLookup(data, id);
        if (!ok)
        {
            if (status == ReplyStatus.Discard)
            {
                return;
            }
            await peer.WriteRecordAsync(Protocol.WriteLookupReply(status)).ConfigureAwait(false);
            return;
        }

        TcpPeer hostPeer = null!;
        byte[] hostKey = [];
        IPEndPoint forwarderEndpoint = null!;
        ReplyStatus? failure = null;
        lock (_mu)
        {
            if (!_hostsTcp.TryGetValue(id, out TcpRegistration? host) ||
                Environment.TickCount64 - host.LastSeenMs > RegistrationTtlMs)
            {
                failure = ReplyStatus.NotFound;
            }
            else
            {
                TcpForwarder? forwarder = PickForwarderTcpLocked();
                if (forwarder is null)
                {
                    failure = ReplyStatus.NoForwarder;
                }
                else
                {
                    hostPeer = host.Peer;
                    hostKey = host.HostKey;
                    forwarderEndpoint = forwarder.Endpoint;
                    _pairs++;
                }
            }
        }
        if (failure is not null)
        {
            await peer.WriteRecordAsync(Protocol.WriteLookupReply(failure.Value)).ConfigureAwait(false);
            return;
        }

        byte[] token = RandomNumberGenerator.GetBytes(Wire.TokenSize);
        byte[]? mac = _config.TokenSecret.Length > 0 ? Protocol.TokenMac(token, _config.TokenSecret) : null;
        byte[] forwarderIp = forwarderEndpoint.Address.GetAddressBytes();
        if (forwarderIp.Length != 4)
        {
            return;
        }
        byte[] forwarderPort = new byte[2];
        BinaryPrimitives.WriteUInt16BigEndian(forwarderPort, (ushort)forwarderEndpoint.Port);
        await peer.WriteRecordAsync(
            Protocol.WriteLookupReplyOk(token, mac, forwarderIp, forwarderPort, hostKey)).ConfigureAwait(false);
        await hostPeer.WriteRecordAsync(
            Protocol.WritePairOffer(token, mac, forwarderIp, forwarderPort)).ConfigureAwait(false);
        Log.Info("tcp paired", ("id", id), ("forwarder", forwarderEndpoint));
    }

    private async Task HandleTcpForwarderHelloAsync(TcpPeer peer, byte[] data)
    {
        if (data.Length < Wire.ForwarderHelloSize ||
            !Protocol.VerifyForwarderHello(data, _config.ForwarderSecret))
        {
            Log.Warn("rejected unauthenticated tcp forwarder hello");
            peer.Close();
            return;
        }
        IPAddress? remote = peer.RemoteAddress;
        if (remote is null || !TryForwarderEndpoint(data, remote, out IPEndPoint? endpoint))
        {
            return;
        }
        string key = endpoint!.ToString();
        lock (_mu)
        {
            bool existed = _fwdTcp.ContainsKey(key);
            _fwdTcp[key] = new TcpForwarder
            {
                Peer = peer,
                Endpoint = endpoint,
                LastSeenMs = Environment.TickCount64,
            };
            if (!existed)
            {
                Log.Info("tcp forwarder joined", ("endpoint", key));
            }
        }
    }

    private void OnTcpClosed(TcpPeer peer)
    {
        lock (_mu)
        {
            foreach (string id in _hostsTcp
                         .Where(entry => entry.Value.Peer == peer).Select(entry => entry.Key).ToList())
            {
                _hostsTcp.Remove(id);
            }
            foreach (string key in _fwdTcp
                         .Where(entry => entry.Value.Peer == peer).Select(entry => entry.Key).ToList())
            {
                _fwdTcp.Remove(key);
            }
        }
    }

    // ------------------------------------------------------------------ sweeper

    private async Task RunSweeperAsync(CancellationToken cancellationToken)
    {
        using var timer = new PeriodicTimer(TimeSpan.FromSeconds(5));
        long lastPruneMs = Environment.TickCount64;
        try
        {
            while (await timer.WaitForNextTickAsync(cancellationToken).ConfigureAwait(false))
            {
                Sweep();
                if (Account is not null && Environment.TickCount64 - lastPruneMs >= 60_000)
                {
                    lastPruneMs = Environment.TickCount64;
                    Account.Prune();
                }
            }
        }
        catch (OperationCanceledException)
        {
        }
    }

    private void Sweep()
    {
        long nowMs = Environment.TickCount64;
        ulong nowSeconds = Protocol.NowSeconds();
        List<string> expiredHosts = [];
        List<string> expiredTcpHosts = [];
        List<string> expiredUdpForwarders = [];
        List<string> expiredTcpForwarders = [];
        List<TcpPeer> closingPeers = [];
        lock (_mu)
        {
            foreach (string digest in _requestProofs
                         .Where(entry => entry.Value < nowSeconds).Select(entry => entry.Key).ToList())
            {
                _requestProofs.Remove(digest);
            }
            foreach (var (id, registration) in _hostsUdp)
            {
                if (nowMs - registration.LastSeenMs > RegistrationTtlMs)
                {
                    expiredHosts.Add(id);
                }
            }
            foreach (string id in expiredHosts)
            {
                _hostsUdp.Remove(id);
            }
            foreach (var (id, registration) in _hostsTcp)
            {
                if (nowMs - registration.LastSeenMs > RegistrationTtlMs)
                {
                    expiredTcpHosts.Add(id);
                    closingPeers.Add(registration.Peer);
                }
            }
            foreach (string id in expiredTcpHosts)
            {
                _hostsTcp.Remove(id);
            }
            foreach (var (key, forwarder) in _fwdUdp)
            {
                if (nowMs - forwarder.LastSeenMs > ForwarderTtlMs)
                {
                    expiredUdpForwarders.Add(key);
                }
            }
            foreach (string key in expiredUdpForwarders)
            {
                _fwdUdp.Remove(key);
            }
            foreach (var (key, forwarder) in _fwdTcp)
            {
                if (nowMs - forwarder.LastSeenMs > ForwarderTtlMs)
                {
                    expiredTcpForwarders.Add(key);
                    closingPeers.Add(forwarder.Peer);
                }
            }
            foreach (string key in expiredTcpForwarders)
            {
                _fwdTcp.Remove(key);
            }
            foreach (string ip in _controlByIp
                         .Where(entry => nowMs - entry.Value.StartMs > ControlWindowMs * 5)
                         .Select(entry => entry.Key).ToList())
            {
                _controlByIp.Remove(ip);
            }
        }
        foreach (TcpPeer peer in closingPeers.Distinct())
        {
            peer.Close();
        }
        foreach (string id in expiredHosts)
        {
            Log.Info("udp registration expired", ("id", id));
        }
        foreach (string id in expiredTcpHosts)
        {
            Log.Info("tcp registration expired", ("id", id));
        }
        foreach (string key in expiredUdpForwarders)
        {
            Log.Info("udp forwarder expired", ("endpoint", key));
        }
        foreach (string key in expiredTcpForwarders)
        {
            Log.Info("tcp forwarder expired", ("endpoint", key));
        }
    }

    // ------------------------------------------------------------------- status

    public StatusResponse Status()
    {
        long nowMs = Environment.TickCount64;
        lock (_mu)
        {
            var output = new StatusResponse
            {
                UptimeSeconds = (nowMs - _startedMs) / 1000,
                Pairs = _pairs,
                Bindings = _bindings.Count,
                AccountConfigured = Account is not null,
            };
            foreach (var (id, registration) in _hostsUdp)
            {
                output.HostsUdp.Add(new HostStatus
                {
                    Id = id,
                    Endpoint = registration.Endpoint.ToString(),
                    LastSeenSeconds = (nowMs - registration.LastSeenMs) / 1000,
                    Key = Convert.ToHexString(registration.HostKey.AsSpan(0, 4)).ToLowerInvariant(),
                    Account = registration.Account,
                    MaxBitrateMbps = registration.MaxBitrate,
                });
            }
            foreach (var (id, registration) in _hostsTcp)
            {
                output.HostsTcp.Add(new HostStatus
                {
                    Id = id,
                    Endpoint = registration.Peer.RemoteEndPoint?.ToString() ?? "",
                    LastSeenSeconds = (nowMs - registration.LastSeenMs) / 1000,
                    Key = Convert.ToHexString(registration.HostKey.AsSpan(0, 4)).ToLowerInvariant(),
                    Account = registration.Account,
                    MaxBitrateMbps = registration.MaxBitrate,
                });
            }
            foreach (UdpForwarder forwarder in _fwdUdp.Values)
            {
                output.ForwardersUdp.Add(new ForwarderStatus
                {
                    Endpoint = forwarder.Endpoint.ToString(),
                    LastSeenSeconds = (nowMs - forwarder.LastSeenMs) / 1000,
                });
            }
            foreach (TcpForwarder forwarder in _fwdTcp.Values)
            {
                output.ForwardersTcp.Add(new ForwarderStatus
                {
                    Endpoint = forwarder.Endpoint.ToString(),
                    LastSeenSeconds = (nowMs - forwarder.LastSeenMs) / 1000,
                });
            }
            output.HostsUdp.Sort((left, right) => string.CompareOrdinal(left.Id, right.Id));
            output.HostsTcp.Sort((left, right) => string.CompareOrdinal(left.Id, right.Id));
            output.ForwardersUdp.Sort((left, right) => string.CompareOrdinal(left.Endpoint, right.Endpoint));
            output.ForwardersTcp.Sort((left, right) => string.CompareOrdinal(left.Endpoint, right.Endpoint));
            return output;
        }
    }
}

/// <summary>One length-framed control connection (u16 little-endian records).</summary>
public sealed class TcpPeer : IDisposable
{
    private readonly TcpClient _client;
    private readonly SemaphoreSlim _writeLock = new(1, 1);
    private int _closed;

    public TcpPeer(TcpClient client)
    {
        _client = client;
        _client.NoDelay = true;
        Stream = client.GetStream();
        // Captured once: the socket throws after Dispose, and /api/status can
        // still list the registration while the closed peer is being removed.
        RemoteEndPoint = client.Client.RemoteEndPoint;
    }

    public NetworkStream Stream { get; }
    public EndPoint? RemoteEndPoint { get; }
    public IPAddress? RemoteAddress => (RemoteEndPoint as IPEndPoint)?.Address;

    public async Task WriteRecordAsync(byte[] record)
    {
        if (Volatile.Read(ref _closed) != 0)
        {
            return;
        }
        byte[] frame = new byte[2 + record.Length];
        BinaryPrimitives.WriteUInt16LittleEndian(frame, (ushort)record.Length);
        record.CopyTo(frame, 2);
        await _writeLock.WaitAsync().ConfigureAwait(false);
        try
        {
            if (Volatile.Read(ref _closed) != 0)
            {
                return;
            }
            await Stream.WriteAsync(frame).ConfigureAwait(false);
            await Stream.FlushAsync().ConfigureAwait(false);
        }
        catch (IOException)
        {
        }
        catch (ObjectDisposedException)
        {
        }
        finally
        {
            _writeLock.Release();
        }
    }

    public void Close()
    {
        if (Interlocked.Exchange(ref _closed, 1) != 0)
        {
            return;
        }
        try
        {
            _client.Close();
        }
        catch (IOException)
        {
        }
    }

    public void Dispose()
    {
        Close();
        Stream.Dispose();
        _writeLock.Dispose();
    }
}
