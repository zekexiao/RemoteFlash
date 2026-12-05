// Security audit trail and login throttling for the admin HTTP listener.
//
// Events are appended to the master SQLite database and the newest
// AuditLog.MaxEvents rows are kept so the table cannot grow without bound.
// Login throttling stays in memory: it only mirrors recent failures and needs
// no durability across a restart. Security-relevant transitions (successful
// logins, blocks, admin mutations) also go to stderr so they survive even if
// the database becomes unavailable.

using System.Net;
using System.Text;

namespace Remoteflash.Master;

public sealed class AuditEvent
{
    public long Time { get; set; }
    public string Kind { get; set; } = "";
    public string Actor { get; set; } = "";
    public string Detail { get; set; } = "";
    public string Remote { get; set; } = "";
}

public sealed class AuditLog
{
    public const int MaxEvents = 2048;
    public const int MaxActorLength = 96;
    public const int MaxDetailLength = 160;

    private readonly object _gate = new();
    private Store? _store;
    private int _count;

    /// <summary>Attaches the database and sizes the in-memory counter from it.</summary>
    public void UseStore(Store? store)
    {
        lock (_gate)
        {
            _store = store;
            _count = 0;
            if (store is null)
            {
                return;
            }
            try
            {
                _count = store.AuditCount();
            }
            catch (Exception error)
            {
                Log.Error("cannot count audit events", ("error", error.Message));
            }
        }
    }

    /// <summary>
    /// Stores one event without touching the process log. Use it for events an
    /// unauthenticated caller can generate at will (failed logins); Record() is
    /// for the low-volume events that belong in the durable log.
    /// </summary>
    public void Add(AuditEvent entry)
    {
        entry.Time = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        entry.Actor = CleanText(entry.Actor, MaxActorLength);
        entry.Detail = CleanText(entry.Detail, MaxDetailLength);
        entry.Remote = CleanText(entry.Remote, MaxActorLength);
        lock (_gate)
        {
            if (_store is null)
            {
                return;
            }
            try
            {
                _store.AddAudit(entry);
            }
            catch (Exception error)
            {
                Log.Error("cannot write audit event", ("error", error.Message));
                return;
            }
            _count++;
            if (_count <= MaxEvents)
            {
                return;
            }
            try
            {
                _store.PruneAudit(MaxEvents);
                _count = MaxEvents;
            }
            catch (Exception error)
            {
                Log.Error("cannot prune audit events", ("error", error.Message));
            }
        }
    }

    public void Record(AuditEvent entry)
    {
        Add(entry);
        Log.Info("audit",
            ("kind", entry.Kind),
            ("actor", CleanText(entry.Actor, MaxActorLength)),
            ("detail", CleanText(entry.Detail, MaxDetailLength)),
            ("remote", CleanText(entry.Remote, MaxActorLength)));
    }

    /// <summary>Returns the newest <paramref name="limit"/> events, newest first.</summary>
    public List<AuditEvent> Recent(int limit)
    {
        Store? store;
        lock (_gate)
        {
            store = _store;
        }
        if (store is null)
        {
            return [];
        }
        try
        {
            return store.RecentAudit(limit);
        }
        catch (Exception error)
        {
            Log.Error("cannot read audit events", ("error", error.Message));
            return [];
        }
    }

    /// <summary>
    /// Strips control characters (log injection) and caps the length by rune
    /// count so one hostile email cannot fill the ring.
    /// </summary>
    public static string CleanText(string value, int limit)
    {
        var builder = new StringBuilder(value.Length);
        foreach (Rune rune in value.EnumerateRunes())
        {
            int scalar = rune.Value;
            if (scalar < 0x20 || scalar == 0x7f)
            {
                continue;
            }
            builder.Append(rune.ToString());
        }
        string trimmed = builder.ToString().Trim();
        var capped = new StringBuilder(trimmed.Length);
        int runes = 0;
        foreach (Rune rune in trimmed.EnumerateRunes())
        {
            if (runes == limit)
            {
                break;
            }
            capped.Append(rune.ToString());
            runes++;
        }
        return capped.ToString();
    }
}

public sealed class LoginAttempt
{
    public int Failures;
    public DateTimeOffset WindowStart;
    public DateTimeOffset BlockedUntil;
    public DateTimeOffset LastSeen;
}

/// <summary>
/// Throttles account login attempts by email and by client host. The maps are
/// created on the first failure.
/// </summary>
public sealed class LoginLimiter
{
    public const int EmailMaxFailures = 5;
    public static readonly TimeSpan EmailWindow = TimeSpan.FromMinutes(15);
    public static readonly TimeSpan EmailBlock = TimeSpan.FromMinutes(5);
    public const int IpMaxFailures = 40;
    public static readonly TimeSpan IpWindow = TimeSpan.FromMinutes(10);
    public static readonly TimeSpan IpBlock = TimeSpan.FromMinutes(5);
    public const int MaxEntries = 4096;

    private readonly object _gate = new();
    private readonly Dictionary<string, LoginAttempt> _byEmail = new(StringComparer.Ordinal);
    private readonly Dictionary<string, LoginAttempt> _byIp = new(StringComparer.Ordinal);

    /// <summary>Applies the same normalization to every attempt for a key.</summary>
    public static string NormalizeKey(string key)
    {
        key = key.Trim().ToLowerInvariant();
        if (key.Length > AccountService.MaxEmailLength)
        {
            key = key[..AccountService.MaxEmailLength];
        }
        return key;
    }

    /// <summary>Reports how long the caller must wait before another attempt.</summary>
    public TimeSpan RetryAfter(string email, string ip, DateTimeOffset now)
    {
        email = NormalizeKey(email);
        lock (_gate)
        {
            TimeSpan emailWait = BlockedFor(_byEmail, email, now);
            TimeSpan ipWait = BlockedFor(_byIp, ip, now);
            return ipWait > emailWait ? ipWait : emailWait;
        }
    }

    private static TimeSpan BlockedFor(Dictionary<string, LoginAttempt> attempts, string key, DateTimeOffset now)
    {
        if (key.Length == 0 || attempts.Count == 0)
        {
            return TimeSpan.Zero;
        }
        if (attempts.TryGetValue(key, out LoginAttempt? attempt) && now < attempt.BlockedUntil)
        {
            return attempt.BlockedUntil - now;
        }
        return TimeSpan.Zero;
    }

    /// <summary>
    /// Records a wrong password (or an unknown email) and returns the block
    /// duration when this attempt crossed a threshold.
    /// </summary>
    public TimeSpan Failure(string email, string ip, DateTimeOffset now)
    {
        email = NormalizeKey(email);
        lock (_gate)
        {
            TimeSpan emailWait = Bump(_byEmail, email, EmailMaxFailures, EmailWindow, EmailBlock, now);
            TimeSpan ipWait = Bump(_byIp, ip, IpMaxFailures, IpWindow, IpBlock, now);
            return ipWait > emailWait ? ipWait : emailWait;
        }
    }

    /// <summary>
    /// Clears the email counter: the password was right, so earlier typos are
    /// no longer evidence of guessing. The IP counter is kept, otherwise one
    /// valid account could reset a shared address bucket.
    /// </summary>
    public void Success(string email)
    {
        email = NormalizeKey(email);
        lock (_gate)
        {
            _byEmail.Remove(email);
        }
    }

    private static TimeSpan Bump(Dictionary<string, LoginAttempt> attempts, string key,
        int max, TimeSpan window, TimeSpan block, DateTimeOffset now)
    {
        if (key.Length == 0)
        {
            return TimeSpan.Zero;
        }
        if (!attempts.TryGetValue(key, out LoginAttempt? attempt))
        {
            if (attempts.Count >= MaxEntries)
            {
                Trim(attempts, now, window);
            }
            attempt = new LoginAttempt { WindowStart = now };
            attempts[key] = attempt;
        }
        else if (now - attempt.WindowStart > window)
        {
            attempt.Failures = 0;
            attempt.WindowStart = now;
            attempt.BlockedUntil = default;
        }
        attempt.Failures++;
        attempt.LastSeen = now;
        if (attempt.Failures < max)
        {
            return TimeSpan.Zero;
        }
        attempt.Failures = 0;
        attempt.WindowStart = now;
        attempt.BlockedUntil = now + block;
        return block;
    }

    /// <summary>
    /// Keeps the table bounded when it is full: first drop entries that are
    /// neither blocked nor inside their counting window, then evict the least
    /// recently seen rows.
    /// </summary>
    private static void Trim(Dictionary<string, LoginAttempt> attempts, DateTimeOffset now, TimeSpan window)
    {
        foreach (var (key, attempt) in attempts.ToList())
        {
            if (now > attempt.BlockedUntil && now - attempt.WindowStart > window)
            {
                attempts.Remove(key);
            }
        }
        while (attempts.Count >= MaxEntries)
        {
            string? oldestKey = null;
            DateTimeOffset oldest = default;
            foreach (var (key, attempt) in attempts)
            {
                if (oldestKey is null || attempt.LastSeen < oldest)
                {
                    oldestKey = key;
                    oldest = attempt.LastSeen;
                }
            }
            if (oldestKey is null)
            {
                return;
            }
            attempts.Remove(oldestKey);
        }
    }

    public int EmailEntries
    {
        get { lock (_gate) { return _byEmail.Count; } }
    }

    public int IpEntries
    {
        get { lock (_gate) { return _byIp.Count; } }
    }
}

public static class HttpAudit
{
    public static string RetryAfterHeader(TimeSpan duration)
    {
        long seconds = (long)Math.Ceiling(duration.TotalSeconds);
        if (seconds < 1)
        {
            seconds = 1;
        }
        return seconds.ToString();
    }

    /// <summary>
    /// The audit identity of an HTTP caller. X-Forwarded-For is deliberately
    /// ignored: without a trusted-proxy configuration it is just a
    /// client-supplied string.
    /// </summary>
    public static string RequestHost(Microsoft.AspNetCore.Http.HttpContext context)
    {
        IPAddress? address = context.Connection.RemoteIpAddress;
        if (address is null)
        {
            return "";
        }
        return address.IsIPv4MappedToIPv6 ? address.MapToIPv4().ToString() : address.ToString();
    }

    public static bool RemoteIsLoopback(string remote)
    {
        if (IPAddress.TryParse(remote, out IPAddress? address))
        {
            return IPAddress.IsLoopback(address);
        }
        return false;
    }
}
