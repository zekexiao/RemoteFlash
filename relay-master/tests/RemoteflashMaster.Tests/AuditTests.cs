using Xunit;

namespace Remoteflash.Master.Tests;

public sealed class AuditTests
{
    private static readonly DateTimeOffset T0 = DateTimeOffset.FromUnixTimeSeconds(1_700_000_000);

    [Fact]
    public void EmailBlockAfterThreshold()
    {
        var limiter = new LoginLimiter();
        const string email = "user@example.com";
        const string ip = "192.0.2.10";
        Assert.Equal(TimeSpan.Zero, limiter.RetryAfter(email, ip, T0));
        for (int i = 0; i < LoginLimiter.EmailMaxFailures - 1; i++)
        {
            Assert.Equal(TimeSpan.Zero, limiter.Failure(email, ip, T0));
        }
        Assert.Equal(LoginLimiter.EmailBlock, limiter.Failure(email, ip, T0));
        Assert.Equal(LoginLimiter.EmailBlock - TimeSpan.FromMinutes(1),
            limiter.RetryAfter(email, "198.51.100.7", T0.AddMinutes(1)));
        // One locked email must not lock unrelated accounts behind the same NAT.
        Assert.Equal(TimeSpan.Zero, limiter.RetryAfter("other@example.com", ip, T0));
        Assert.Equal(TimeSpan.Zero,
            limiter.RetryAfter(email, ip, T0 + LoginLimiter.EmailBlock + TimeSpan.FromSeconds(1)));
    }

    [Fact]
    public void SuccessResetsTheEmailCounter()
    {
        var limiter = new LoginLimiter();
        const string email = "user@example.com";
        const string ip = "192.0.2.10";
        for (int i = 0; i < LoginLimiter.EmailMaxFailures - 1; i++)
        {
            limiter.Failure(email, ip, T0);
        }
        limiter.Success(email);
        for (int i = 0; i < LoginLimiter.EmailMaxFailures - 1; i++)
        {
            Assert.Equal(TimeSpan.Zero, limiter.Failure(email, ip, T0));
        }
    }

    [Fact]
    public void IpBlockAfterThreshold()
    {
        var limiter = new LoginLimiter();
        const string ip = "203.0.113.7";
        TimeSpan wait = TimeSpan.Zero;
        for (int i = 0; i < LoginLimiter.IpMaxFailures; i++)
        {
            wait = limiter.Failure($"user{i}@example.com", ip, T0);
        }
        Assert.Equal(LoginLimiter.IpBlock, wait);
        Assert.Equal(LoginLimiter.IpBlock, limiter.RetryAfter("fresh@example.com", ip, T0));
    }

    [Fact]
    public void KeyNormalizationSharesBuckets()
    {
        var limiter = new LoginLimiter();
        for (int i = 0; i < LoginLimiter.EmailMaxFailures; i++)
        {
            limiter.Failure(" User@Example.com ", "192.0.2.10", T0);
        }
        Assert.Equal(LoginLimiter.EmailBlock,
            limiter.RetryAfter("user@example.com", "192.0.2.10", T0));

        var huge = new LoginLimiter();
        string key = new('z', 10_000);
        huge.Failure(key + "a", "192.0.2.11", T0);
        huge.Failure(key + "b", "192.0.2.11", T0);
        Assert.Equal(1, huge.EmailEntries);
    }

    [Fact]
    public void LimiterStaysBounded()
    {
        var limiter = new LoginLimiter();
        for (int i = 0; i < LoginLimiter.MaxEntries + 200; i++)
        {
            limiter.Failure($"user{i}@example.com", $"198.51.100.{i % 250}", T0);
        }
        Assert.True(limiter.EmailEntries <= LoginLimiter.MaxEntries);
        Assert.True(limiter.IpEntries <= LoginLimiter.MaxEntries);
    }

    [Fact]
    public void AuditLogStaysBounded()
    {
        string dir = Path.Combine(Path.GetTempPath(), "rf-audit-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            using Store store = Store.Open(Path.Combine(dir, "relay.db"))!;
            var log = new AuditLog();
            log.UseStore(store);
            for (int i = 0; i < AuditLog.MaxEvents + 17; i++)
            {
                log.Add(new AuditEvent
                {
                    Kind = "login_fail",
                    Actor = $"user{i}@example.com",
                    Detail = "x",
                });
            }
            List<AuditEvent> events = log.Recent(AuditLog.MaxEvents * 2);
            Assert.Equal(AuditLog.MaxEvents, events.Count);
            Assert.Equal($"user{AuditLog.MaxEvents + 16}@example.com", events[0].Actor);
            Assert.Equal("user17@example.com", events[^1].Actor);
        }
        finally
        {
            try
            {
                Directory.Delete(dir, true);
            }
            catch (IOException)
            {
            }
        }
    }

    [Fact]
    public void CleanTextStripsControlCharactersAndCapsRunes()
    {
        Assert.Equal("abc", AuditLog.CleanText("  a\nb\r\tc\u0000  ", 8));
        Assert.Equal(16, AuditLog.CleanText(new string('x', 1000), 16).Length);
    }
}
