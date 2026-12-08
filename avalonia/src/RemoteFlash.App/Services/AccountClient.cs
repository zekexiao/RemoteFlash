using System.Buffers.Binary;
using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace RemoteFlash.App.Services;

public sealed class AccountException : Exception
{
    public AccountException(string message, int status = 0, string code = "")
        : base(message)
    {
        Status = status;
        Code = code;
    }

    public int Status { get; }
    public string Code { get; }

    // A revoked/expired account is definitive; a network failure is not.
    public bool IsAuthorizationFailure => Status is 401 or 403 or 404;
}

public sealed record AccountLogin(string Token, string Email, string Plan);

public sealed record AccountDevice(string DeviceId, string Name, bool Owner, string Permission, string? Plan);

public sealed record AccountTicket(byte[] Bytes, long ExpiresAt);

public sealed record AccountEnrollment(string Code, int ExpiresIn);

public sealed record AccountClaim(string DeviceId, byte[] Cert, string RefreshToken, string Plan, long CertExpiresAt);

public sealed record AccountCertRefresh(string DeviceId, byte[] Cert, string Plan, long CertExpiresAt);

// Deployment capabilities reported by GET /v1/meta. The account listener and
// the relay listener share one master; the client must not guess from the
// presence of an address whether account login or an access key applies.
public sealed record MasterCapabilities(bool Account, bool AccessKey, int TicketTtl, int EnrollmentTtl);

// Minimal client for the master's account control plane. The same endpoints
// are documented in relay/master/README.md; requests are intentionally plain
// JSON so the Android client stays independent of any generated SDK.
internal sealed class AccountApi(Func<HttpProxyOptions> getProxy)
{
    private static HttpClient CreateClient(HttpProxyOptions proxy)
    {
        if (proxy.Enabled && !HttpProxyOptions.TryParseAddress(proxy.Address, out _))
            throw new AccountException(Strings.InvalidProxyAddress);
        var handler = proxy.CreateHandler();
        handler.AllowAutoRedirect = false;
        handler.ConnectTimeout = TimeSpan.FromSeconds(10);
        return new HttpClient(handler) { Timeout = TimeSpan.FromSeconds(15) };
    }

    private static Uri Endpoint(string server, string path)
    {
        var text = server.Trim().TrimEnd('/');
        if (text.Length == 0)
            throw new AccountException(Strings.MissingMasterAddress);

        if (!Uri.TryCreate(text, UriKind.Absolute, out var uri) || uri.Host.Length == 0 ||
            uri.UserInfo.Length != 0 || !string.IsNullOrEmpty(uri.Query) || !string.IsNullOrEmpty(uri.Fragment))
            throw new AccountException(Strings.InvalidMasterServerAddress);

        var loopback = uri.Host is "127.0.0.1" or "::1" or "localhost";
        if (uri.Scheme == Uri.UriSchemeHttp && !loopback)
            throw new AccountException(Strings.TheAccountServerMustUseHTTPS);
        if (uri.Scheme != Uri.UriSchemeHttps && uri.Scheme != Uri.UriSchemeHttp)
            throw new AccountException(Strings.TheAccountServerMustUseHTTPS);

        return new Uri(uri, path);
    }

    private async Task<JsonDocument> RequestAsync(
        string server,
        HttpMethod method,
        string path,
        JsonObject? body = null,
        string? token = null,
        CancellationToken cancellationToken = default)
    {
        using var request = new HttpRequestMessage(method, Endpoint(server, path));
        if (token is { Length: > 0 })
            request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
        if (body is not null)
            request.Content = new StringContent(body.ToJsonString(), Encoding.UTF8, "application/json");

        using var http = CreateClient(getProxy());
        HttpResponseMessage response;
        try
        {
            response = await http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken)
                .ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
        {
            throw new AccountException(Strings.AccountServerTimedOut);
        }
        catch (HttpRequestException)
        {
            throw new AccountException(Strings.CouldNotConnectToTheAccountServer);
        }

        using (response)
        {
            var text = await response.Content.ReadAsStringAsync(cancellationToken).ConfigureAwait(false);
            JsonDocument document;
            try
            {
                document = text.Length == 0
                    ? JsonDocument.Parse("{}")
                    : JsonDocument.Parse(text);
            }
            catch (JsonException)
            {
                document = JsonDocument.Parse("{}");
            }

            if ((int)response.StatusCode is < 200 or >= 300)
            {
                var root = document.RootElement;
                var message = root.ValueKind == JsonValueKind.Object ? String(root, "message") : "";
                var code = root.ValueKind == JsonValueKind.Object ? String(root, "error") : "";
                document.Dispose();
                throw new AccountException(
                    ErrorMessage(code, message, (int)response.StatusCode),
                    (int)response.StatusCode,
                    code);
            }

            return document;
        }
    }

    internal static string ErrorMessage(string code, string message, int statusCode) => code switch
    {
        "bad_code" => Strings.AccountBadCode,
        "bad_credentials" => Strings.AccountBadCredentials,
        "bad_device_credential" => Strings.AccountBadDeviceCredential,
        "bad_host_key" => Strings.AccountBadHostKey,
        "bad_json" => Strings.AccountBadJson,
        "bad_permission" => Strings.AccountBadPermission,
        "bad_request" => Strings.AccountBadRequest,
        "device_limit" => Strings.AccountDeviceLimit,
        "disabled" => Strings.AccountDisabled,
        "email_taken" => Strings.AccountEmailTaken,
        "forbidden" => Strings.AccountForbidden,
        "id_space_exhausted" => Strings.AccountIdSpaceExhausted,
        "internal" => Strings.AccountInternalError,
        "invalid_email" => Strings.AccountInvalidEmail,
        "method_not_allowed" => Strings.AccountMethodNotAllowed,
        "no_such_user" => Strings.AccountNoSuchUser,
        "not_found" => Strings.AccountNotFound,
        "rate_limited" => Strings.AccountRateLimited,
        "self_share" => Strings.AccountSelfShare,
        "unauthorized" => Strings.AccountUnauthorized,
        "weak_password" => Strings.AccountWeakPassword,
        _ => message.Length > 0 ? message : Strings.Format(Strings.AccountServerReturnedHTTP, statusCode),
    };

    private static string String(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String
            ? value.GetString() ?? ""
            : "";

    private static long Number(JsonElement element, string name)
    {
        if (!element.TryGetProperty(name, out var value))
            return 0;
        return value.ValueKind switch
        {
            JsonValueKind.Number when value.TryGetInt64(out var number) => number,
            JsonValueKind.String when long.TryParse(value.GetString(), out var number) => number,
            _ => 0,
        };
    }

    private static bool Flag(JsonElement element, string name) =>
        element.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.True;

    /// <summary>
    /// Reads the master's deployment capabilities. /v1/meta is deliberately
    /// unauthenticated and contains no user or device data.
    /// </summary>
    internal async Task<MasterCapabilities> MetaAsync(
        string server,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Get,
            "/v1/meta",
            cancellationToken: cancellationToken).ConfigureAwait(false);
        var root = document.RootElement;
        return new MasterCapabilities(
            Flag(root, "account"),
            Flag(root, "access_key"),
            (int)Number(root, "ticket_ttl"),
            (int)Number(root, "enrollment_ttl"));
    }

    internal async Task<AccountLogin> LoginAsync(
        string server,
        string email,
        string password,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Post,
            "/v1/login",
            new JsonObject { ["email"] = email.Trim(), ["password"] = password },
            cancellationToken: cancellationToken).ConfigureAwait(false);
        var root = document.RootElement;
        var token = String(root, "token");
        if (token.Length == 0)
            throw new AccountException(Strings.MissingLoginCredentials);
        var user = root.TryGetProperty("user", out var value) ? value : default;
        return new AccountLogin(
            token,
            user.ValueKind == JsonValueKind.Object ? String(user, "email") : email.Trim(),
            user.ValueKind == JsonValueKind.Object ? String(user, "plan") : "free");
    }

    internal async Task<AccountLogin> SignupAsync(
        string server,
        string email,
        string password,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Post,
            "/v1/signup",
            new JsonObject { ["email"] = email.Trim(), ["password"] = password },
            cancellationToken: cancellationToken).ConfigureAwait(false);
        var root = document.RootElement;
        var token = String(root, "token");
        if (token.Length == 0)
            throw new AccountException(Strings.MissingLoginCredentials);
        var user = root.TryGetProperty("user", out var value) ? value : default;
        return new AccountLogin(
            token,
            user.ValueKind == JsonValueKind.Object ? String(user, "email") : email.Trim(),
            user.ValueKind == JsonValueKind.Object ? String(user, "plan") : "free");
    }

    internal async Task LogoutAsync(
        string server,
        string token,
        CancellationToken cancellationToken = default)
    {
        if (token.Length == 0)
            return;
        using var _ = await RequestAsync(
            server,
            HttpMethod.Post,
            "/v1/logout",
            new JsonObject(),
            token,
            cancellationToken).ConfigureAwait(false);
    }

    internal async Task<IReadOnlyList<AccountDevice>> DevicesAsync(
        string server,
        string token,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Get,
            "/v1/devices",
            token: token,
            cancellationToken: cancellationToken).ConfigureAwait(false);
        if (!document.RootElement.TryGetProperty("devices", out var list) || list.ValueKind != JsonValueKind.Array)
            return [];
        var devices = new List<AccountDevice>();
        foreach (var item in list.EnumerateArray())
        {
            if (item.ValueKind != JsonValueKind.Object)
                continue;
            var id = String(item, "device_id");
            if (id.Length == 0)
                continue;
            devices.Add(new AccountDevice(
                id,
                String(item, "name"),
                item.TryGetProperty("owner", out var owner) && owner.ValueKind == JsonValueKind.True,
                String(item, "permission"),
                item.TryGetProperty("plan", out var plan) && plan.ValueKind == JsonValueKind.String
                    ? plan.GetString()
                    : null));
        }
        return devices;
    }

    internal async Task<AccountTicket> TicketAsync(
        string server,
        string token,
        string deviceId,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Post,
            $"/v1/devices/{Uri.EscapeDataString(deviceId)}/ticket",
            new JsonObject(),
            token,
            cancellationToken).ConfigureAwait(false);
        var root = document.RootElement;
        var encoded = String(root, "ticket");
        if (encoded.Length == 0)
            throw new AccountException(Strings.MissingSessionTicket);
        try
        {
            return new AccountTicket(Convert.FromBase64String(encoded), Number(root, "expires_at"));
        }
        catch (FormatException)
        {
            throw new AccountException(Strings.InvalidSessionTicket);
        }
    }

    internal async Task<AccountEnrollment> CreateEnrollmentAsync(
        string server,
        string token,
        string name,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Post,
            "/v1/enrollments",
            new JsonObject { ["name"] = name.Trim() },
            token,
            cancellationToken).ConfigureAwait(false);
        var code = String(document.RootElement, "code");
        if (code.Length == 0)
            throw new AccountException(Strings.MissingEnrollmentCode);
        return new AccountEnrollment(code, (int)Number(document.RootElement, "expires_in"));
    }

    internal async Task<AccountClaim> ClaimAsync(
        string server,
        string code,
        byte[] hostKey,
        string wantedDeviceId,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Post,
            "/v1/claim",
            new JsonObject
            {
                ["code"] = code.Trim(),
                ["host_key"] = Convert.ToBase64String(hostKey),
                ["device_id"] = wantedDeviceId.Trim(),
            },
            cancellationToken: cancellationToken).ConfigureAwait(false);
        var root = document.RootElement;
        var deviceId = RequiredDeviceId(root);
        var cert = DecodeCert(root);
        var refreshToken = String(root, "refresh_token");
        if (refreshToken.Length == 0)
            throw new AccountException(Strings.MissingRefreshCredential);
        return new AccountClaim(deviceId, cert, refreshToken, String(root, "plan"), CertExpiresAt(cert));
    }

    internal async Task<AccountCertRefresh> RefreshCertAsync(
        string server,
        string deviceId,
        string refreshToken,
        byte[] hostKey,
        CancellationToken cancellationToken = default)
    {
        using var document = await RequestAsync(
            server,
            HttpMethod.Post,
            "/v1/devices/refresh",
            new JsonObject
            {
                ["device_id"] = deviceId,
                ["refresh_token"] = refreshToken,
                ["host_key"] = Convert.ToBase64String(hostKey),
            },
            cancellationToken: cancellationToken).ConfigureAwait(false);
        var root = document.RootElement;
        var cert = DecodeCert(root);
        var returnedId = String(root, "device_id");
        return new AccountCertRefresh(
            ValidDeviceId(returnedId) ? returnedId : deviceId,
            cert,
            String(root, "plan"),
            CertExpiresAt(cert));
    }

    internal async Task ShareDeviceAsync(
        string server,
        string token,
        string deviceId,
        string email,
        string permission,
        CancellationToken cancellationToken = default)
    {
        using var _ = await RequestAsync(
            server,
            HttpMethod.Post,
            $"/v1/devices/{Uri.EscapeDataString(deviceId)}/share",
            new JsonObject { ["email"] = email.Trim(), ["permission"] = permission },
            token,
            cancellationToken).ConfigureAwait(false);
    }

    /// <summary>
    /// Unregisters a device owned by the signed-in account. The master also
    /// drops the relay binding, so the 9-digit id stops resolving immediately
    /// and the plan slot is freed.
    /// </summary>
    internal async Task DeleteDeviceAsync(
        string server,
        string token,
        string deviceId,
        CancellationToken cancellationToken = default)
    {
        using var _ = await RequestAsync(
            server,
            HttpMethod.Delete,
            $"/v1/devices/{Uri.EscapeDataString(deviceId)}",
            token: token,
            cancellationToken: cancellationToken).ConfigureAwait(false);
    }

    private static string RequiredDeviceId(JsonElement root)
    {
        var deviceId = String(root, "device_id");
        if (!ValidDeviceId(deviceId))
            throw new AccountException(Strings.InvalidAccountDeviceId);
        return deviceId;
    }

    private static bool ValidDeviceId(string value) =>
        value.Length == 9 && value.All(char.IsAsciiDigit);

    private static byte[] DecodeCert(JsonElement root)
    {
        var encoded = String(root, "cert");
        if (encoded.Length == 0)
            throw new AccountException(Strings.MissingDeviceCertificate);
        byte[] cert;
        try
        {
            cert = Convert.FromBase64String(encoded);
        }
        catch (FormatException)
        {
            throw new AccountException(Strings.InvalidDeviceCertificate);
        }
        // relay_protocol.h: DeviceCertSize = 1 + 9 + 32 + 16 + 8 + 8 + 2 + 64.
        if (cert.Length != 140)
            throw new AccountException(Strings.InvalidCertificateLength);
        return cert;
    }

    private static long CertExpiresAt(byte[] cert) =>
        (long)BinaryPrimitives.ReadUInt64LittleEndian(cert.AsSpan(1 + 9 + 32 + 16 + 8));
}
