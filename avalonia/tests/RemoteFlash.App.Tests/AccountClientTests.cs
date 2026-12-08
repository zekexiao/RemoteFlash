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

    private static async Task<(T Result, string Body)> ExchangeAsync<T>(
        Func<AccountApi, string, CancellationToken, Task<T>> send, string path, string response, int status = 200)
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
            $"HTTP/1.1 {status} Result\r\nContent-Length: {Encoding.UTF8.GetByteCount(response)}\r\n\r\n{response}"), ct);
        return (await result, new string(body));
    }
}
