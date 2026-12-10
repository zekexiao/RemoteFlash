using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using RemoteFlash.App.Services;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class AccountClientTests
{
    [Theory]
    [InlineData(false, "[]", "user@example.test", "free")]
    [InlineData(true, """{"email":42,"plan":"pro"}""", "", "pro")]
    public async Task AuthenticationWritesCredentialsAndUsesLegacyResponseDefaults(
        bool signup, string user, string expectedEmail, string expectedPlan)
    {
        var (login, body) = await ExchangeAsync(
            (api, url, ct) => signup
                ? api.SignupAsync(url, " user@example.test ", "test password", ct)
                : api.LoginAsync(url, " user@example.test ", "test password", ct),
            signup ? "/v1/signup" : "/v1/login",
            $$"""{"token":"test token","user":{{user}}}""");

        using var request = JsonDocument.Parse(body);
        Assert.Equal("user@example.test", request.RootElement.GetProperty("email").GetString());
        Assert.Equal("test password", request.RootElement.GetProperty("password").GetString());
        Assert.Equal(new AccountLogin("test token", expectedEmail, expectedPlan), login);
    }

    [Fact]
    public async Task CapabilitiesKeepExactKeysAndTolerantTypes()
    {
        var (capabilities, _) = await ExchangeAsync((api, url, ct) => api.MetaAsync(url, ct), "/v1/meta",
            """{"account":true,"access_key":"true","ticket_ttl":" +42 ","enrollment_ttl":{},"Account":false}""");
        Assert.Equal(new MasterCapabilities(true, false, 42, 0), capabilities);
    }

    [Fact]
    public async Task BrowserSignInResolvesRelativeUrlAgainstServerOrigin()
    {
        var ((error, seen, expected), _) = await ExchangeAsync(async (api, url, ct) =>
        {
            Uri? seen = null;
            var expected = new Uri(new Uri(url), "/v1/signin?state=test-state");
            var error = await Assert.ThrowsAsync<AccountException>(() => api.LoginBrowserAsync(url, (uri, confirmation) =>
            {
                seen = uri;
                Assert.Equal("ABCDEF012345", confirmation);
                return Task.FromResult(false);
            }, ct));
            return (error, seen, expected);
        }, "/v1/signin/start", SignInStartResponse("/v1/signin?state=test-state"));

        Assert.Equal(Strings.BrowserSignInUnavailable, error.Message);
        Assert.Equal(expected, seen);
    }

    [Fact]
    public async Task BrowserSignInAcceptsAbsoluteHttpsUrl()
    {
        const string signinUrl = "https://idp.example.test/authorize?client_id=remoteflash";
        var ((error, seen), _) = await ExchangeAsync(async (api, url, ct) =>
        {
            Uri? seen = null;
            var error = await Assert.ThrowsAsync<AccountException>(() => api.LoginBrowserAsync(url, (uri, _) =>
            {
                seen = uri;
                return Task.FromResult(false);
            }, ct));
            return (error, seen);
        }, "/v1/signin/start", SignInStartResponse(signinUrl));

        Assert.Equal(Strings.BrowserSignInUnavailable, error.Message);
        Assert.Equal(new Uri(signinUrl), seen);
    }

    [Fact]
    public void BrowserSignInRejectsSchemeRelativeUrlOnSecureOrigin()
    {
        var error = Assert.Throws<AccountException>(() => AccountApi.ResolveBrowserSignInUri(
            "https://accounts.example.test", "//evil.example.test/signin"));
        Assert.Equal(Strings.MissingLoginCredentials, error.Message);
    }

    [Theory]
    [InlineData("http://evil.example.test/signin")]
    [InlineData("//evil.example.test/signin")]
    public async Task BrowserSignInRejectsUnsafeUrls(string signinUrl)
    {
        var ((error, launched), _) = await ExchangeAsync(async (api, url, ct) =>
        {
            var launched = false;
            var error = await Assert.ThrowsAsync<AccountException>(() => api.LoginBrowserAsync(url, (_, _) =>
            {
                launched = true;
                return Task.FromResult(false);
            }, ct));
            return (error, launched);
        }, "/v1/signin/start", SignInStartResponse(signinUrl));

        Assert.False(launched);
        Assert.Equal(Strings.MissingLoginCredentials, error.Message);
    }

    private static string SignInStartResponse(string url) => JsonSerializer.Serialize(new
    {
        url,
        poll = new string('a', 43),
        confirmation = "ABCDEF012345",
    });

    [Fact]
    public async Task DevicesSkipInvalidEntriesWithoutDroppingValidOnes()
    {
        var (devices, _) = await ExchangeAsync((api, url, ct) => api.DevicesAsync(url, "test token", ct), "/v1/devices",
            """{"devices":[[],null,{"device_id":42},{"device_id":"123456789","owner":true,"name":false}]}""");
        Assert.Equal(new AccountDevice("123456789", "", true, "", null), Assert.Single(devices));
    }

    [Theory]
    [InlineData("not JSON", "", "")]
    [InlineData("[]", "", "")]
    [InlineData("""{"error":"custom","message":"server message"}""", "custom", "server message")]
    public async Task InvalidHttpResponsesKeepStatusAndFallbackMessage(string json, string code, string message)
    {
        var error = await Assert.ThrowsAsync<AccountException>(() =>
            ExchangeAsync((api, url, ct) => api.MetaAsync(url, ct), "/v1/meta", json, 503));
        Assert.Equal(503, error.Status);
        Assert.Equal(code, error.Code);
        Assert.Equal(AccountApi.ErrorMessage(code, message, 503), error.Message);
    }

    [Theory]
    [InlineData(401, """{"error":"unauthorized","message":"请先登录"}""", "", "sign-in")]
    [InlineData(403, """{"error":"forbidden","message":"No organization access"}""", "", "permission")]
    [InlineData(403, """{"error":"forbidden","message":"No organization access"}""", "existing session", "lease")]
    [InlineData(503, "Service Unavailable", "", "server")]
    public async Task EnterpriseGrantsClassifyMasterResponses(int status, string body, string renewal, string expected)
    {
        var error = await Assert.ThrowsAsync<AccountException>(() =>
            ExchangeAsync((api, url, _) => api.SessionGrantAsync(url, "test token", "123456789", new byte[32], renewal),
                "/v2/devices/123456789/session-grants", body, status));
        var failure = EnterpriseErrors.Classify(error, renewing: renewal.Length > 0);
        Assert.Equal(expected switch
        {
            "sign-in" => Strings.EnterpriseSignInExpired,
            "permission" => Strings.EnterprisePermissionDenied,
            "lease" => Strings.EnterpriseLeaseEnded,
            _ => Strings.EnterpriseServerUnavailable,
        }, EnterpriseErrors.Describe(failure));
    }

    [Fact]
    public void EnterpriseTransportFailureDoesNotLookLikeAnExpiredSignInOrLease()
    {
        var error = new AccountException(Strings.AccountServerTimedOut, code: "server_unreachable");
        Assert.Equal(EnterpriseFailure.ServerUnavailable, EnterpriseErrors.Classify(error, renewing: true));
    }

    [Fact]
    public async Task EnterpriseGrantLifetimeDoesNotDependOnClientWallClock()
    {
        var issuedAt = (ulong)DateTimeOffset.UtcNow.ToUnixTimeSeconds() - 30;
        var grantBytes = new byte[271];
        "RFSG\u0006"u8.CopyTo(grantBytes);
        BinaryPrimitives.WriteUInt64LittleEndian(grantBytes.AsSpan(143), issuedAt);
        BinaryPrimitives.WriteUInt64LittleEndian(grantBytes.AsSpan(151), issuedAt + 30);
        var (grant, _) = await ExchangeAsync(
            (api, url, _) => api.SessionGrantAsync(url, "test token", "123456789", new byte[32], ""),
            "/v2/devices/123456789/session-grants", $$"""{"grant":"{{Convert.ToBase64String(grantBytes)}}"}""", 201);

        Assert.True(grant.ExpiresAt <= (ulong)DateTimeOffset.UtcNow.ToUnixTimeSeconds());
        Assert.InRange(grant.Remaining, TimeSpan.FromSeconds(1), TimeSpan.FromSeconds(30));
    }

    [Fact]
    public async Task EnterpriseGrantWithUnknownResponseCharsetReportsAnInvalidResponse()
    {
        var error = await Assert.ThrowsAsync<AccountException>(() =>
            ExchangeAsync((api, url, _) => api.SessionGrantAsync(url, "test token", "123456789", new byte[32], ""),
                "/v2/devices/123456789/session-grants", """{"grant":"invalid"}""", 201,
                "application/json; charset=not-an-encoding"));
        Assert.Equal(EnterpriseFailure.ServerUnavailable, EnterpriseErrors.Classify(error));
    }

    private static async Task<(T Result, string Body)> ExchangeAsync<T>(
        Func<AccountApi, string, CancellationToken, Task<T>> send, string path, string response, int status = 200,
        string contentType = "application/json")
    {
        using var listener = new TcpListener(IPAddress.Loopback, 0);
        listener.Start();
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        var ct = timeout.Token;
        var result = send(new AccountApi(() => new HttpProxyOptions(false, "")), $"http://{listener.LocalEndpoint}", ct);

        using var client = await listener.AcceptTcpClientAsync(ct);
        using var stream = client.GetStream();
        using var reader = new StreamReader(stream, Encoding.UTF8, leaveOpen: true);
        Assert.Equal(path, (await reader.ReadLineAsync(ct))!.Split(' ')[1]);
        var length = 0;
        while (await reader.ReadLineAsync(ct) is { Length: > 0 } line)
            if (line.StartsWith("Content-Length: ", StringComparison.OrdinalIgnoreCase))
                length = int.Parse(line.AsSpan("Content-Length: ".Length));
        var body = new char[length];
        if (length > 0)
            Assert.Equal(length, await reader.ReadBlockAsync(body, ct));

        await stream.WriteAsync(Encoding.UTF8.GetBytes(
            $"HTTP/1.1 {status} Result\r\nContent-Type: {contentType}\r\nContent-Length: {Encoding.UTF8.GetByteCount(response)}\r\n\r\n{response}"), ct);
        return (await result, new string(body));
    }
}
