using System.Collections.Concurrent;
using System.Security.Cryptography;
using System.Text;
using Microsoft.AspNetCore.WebUtilities;

namespace Remoteflash.Master;

public sealed class PasswordSignIn
{
    private sealed class Flow(string pollKey, string confirmation)
    {
        public string PollKey { get; } = pollKey;
        public string Confirmation { get; } = confirmation;
        public DateTimeOffset Expires { get; } = DateTimeOffset.UtcNow.AddMinutes(4);
        public string? UserId { get; set; }
        public bool Approved { get; set; }
    }

    private readonly object _gate = new();
    private readonly ConcurrentDictionary<string, Flow> _states = new(StringComparer.Ordinal);
    private readonly ConcurrentDictionary<string, Flow> _poll = new(StringComparer.Ordinal);

    private static string Random() => WebEncoders.Base64UrlEncode(RandomNumberGenerator.GetBytes(32));
    private static AccountException Invalid() => new(401, "signin_invalid", "Browser sign-in could not be verified");

    public OidcStart Start()
    {
        lock (_gate)
        {
            foreach (var (key, flow) in _poll)
                if (flow.Expires <= DateTimeOffset.UtcNow)
                    _poll.TryRemove(key, out _);
            foreach (var (key, flow) in _states)
                if (flow.Expires <= DateTimeOffset.UtcNow)
                    _states.TryRemove(key, out _);
            if (_poll.Count >= 256)
                throw new AccountException(429, "rate_limited", "Too many pending sign-ins");
            string state = Random(), poll = Random();
            var created = new Flow(poll, Convert.ToHexString(RandomNumberGenerator.GetBytes(6)));
            _states[state] = created;
            _poll[poll] = created;
            return new OidcStart("/v1/signin?state=" + state, poll, created.Confirmation);
        }
    }

    public bool Pending(string state)
    {
        if (state.Length != 43 || !_states.TryGetValue(state, out var flow))
            return false;
        lock (flow)
            return flow.Expires > DateTimeOffset.UtcNow && !flow.Approved;
    }

    public void Approve(string state, string confirmation, Func<string> authenticate)
    {
        if (state.Length != 43 || !_states.TryGetValue(state, out var flow))
            throw Invalid();
        lock (flow)
        {
            if (flow.Expires <= DateTimeOffset.UtcNow || flow.Approved ||
                !CryptographicOperations.FixedTimeEquals(Encoding.ASCII.GetBytes(flow.Confirmation),
                    Encoding.ASCII.GetBytes(confirmation.Trim().ToUpperInvariant())))
                throw Invalid();
            string userId = authenticate();
            flow.UserId = userId;
            flow.Approved = true;
            _states.TryRemove(state, out _);
        }
    }

    public string? Consume(string poll)
    {
        if (poll.Length != 43 || !_poll.TryGetValue(poll, out var flow) || flow.Expires <= DateTimeOffset.UtcNow)
            throw Invalid();
        lock (flow)
        {
            if (!flow.Approved || flow.UserId is null)
                return null;
            if (!_poll.TryRemove(poll, out _))
                throw Invalid();
            return flow.UserId;
        }
    }
}
