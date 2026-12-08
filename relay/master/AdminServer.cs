// Legacy shares a listener; enterprise maps public and private routes on separate listeners.

using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.Logging;

namespace Remoteflash.Master;

public sealed class AdminServer(Master master, bool publicListener = false)
{
    private static readonly byte[] AdminPage = LoadResource("admin.html");
    private static readonly byte[] AdminCss = LoadResource("admin.css");
    private static readonly byte[] AdminJs = LoadResource("admin.js");
    private static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web);

    private readonly Config _config = master.Config;
    private WebApplication? _app;

    private static byte[] LoadResource(string name)
    {
        using Stream stream = typeof(AdminServer).Assembly.GetManifestResourceStream(name)
            ?? throw new InvalidOperationException($"{name} is missing from the assembly");
        using var memory = new MemoryStream();
        stream.CopyTo(memory);
        return memory.ToArray();
    }

    public async Task StartAsync(CancellationToken cancellationToken)
    {
        string address = publicListener ? _config.PublicAddr : _config.AdminAddr;
        if (address.Length == 0)
        {
            return;
        }
        IPEndPoint endpoint;
        try
        {
            endpoint = Config.ResolveAdminEndpoint(address);
        }
        catch (Exception error)
        {
            throw new InvalidOperationException($"invalid HTTP listen address \"{address}\": {error.Message}", error);
        }

        var builder = WebApplication.CreateSlimBuilder(new WebApplicationOptions { Args = [] });
        builder.Logging.ClearProviders();
        builder.WebHost.ConfigureKestrel(options =>
        {
            options.AddServerHeader = false;
            if (endpoint.Address.Equals(IPAddress.Any))
            {
                options.ListenAnyIP(endpoint.Port);
            }
            else
            {
                options.Listen(endpoint.Address, endpoint.Port);
            }
        });
        WebApplication app = builder.Build();
        app.Use(HandleErrorsAsync);
        MapEndpoints(app);
        try
        {
            await app.StartAsync(cancellationToken).ConfigureAwait(false);
        }
        catch
        {
            await app.DisposeAsync().ConfigureAwait(false);
            throw;
        }
        _app = app;
    }

    public async Task StopAsync()
    {
        if (_app is not null)
        {
            await _app.StopAsync().ConfigureAwait(false);
            await _app.DisposeAsync().ConfigureAwait(false);
            _app = null;
        }
    }

    private void MapEndpoints(WebApplication app)
    {
        string get = HttpMethods.Get, post = HttpMethods.Post, delete = HttpMethods.Delete;

        // Match all verbs so each endpoint can preserve its 404/405 body and auth precedence.
        void Map(string pattern, string? method, RequestDelegate handler, bool legacyAdmin = false,
            bool hideOtherMethods = false)
        {
            string[] segments = pattern.Split('/');
            app.Map(pattern, context =>
            {
                if (!ExactPath(context, segments))
                {
                    return NotFound(context);
                }
                if (legacyAdmin && !AdminAllowed(context))
                {
                    return Text(context, 401, "unauthorized\n");
                }
                if (method is not null && !HttpMethods.Equals(context.Request.Method, method))
                {
                    return hideOtherMethods ? NotFound(context) : legacyAdmin
                        ? Text(context, 405, "method not allowed\n")
                        : Json(context, new ErrorResponse("method_not_allowed", "请求方法不支持"), 405);
                }
                return handler(context);
            });
        }

        if (!publicListener)
        {
            Map("/", null, c => Asset(c, AdminPage, "text/html; charset=utf-8"));
            Map("/admin.css", null, c => Asset(c, AdminCss, "text/css; charset=utf-8"));
            Map("/admin.js", null, c => Asset(c, AdminJs, "text/javascript; charset=utf-8"));
            Map("/api/status", null, c => Json(c, master.Status()), legacyAdmin: true);
            Map("/api/audit", get, c => Json(c, new AuditResponse(master.Audit.Recent(
                int.TryParse(c.Request.Query["limit"], out int limit) ? Math.Clamp(limit, 1, 500) : 100))),
                legacyAdmin: true);
            Map("/api/forget-id", post, ForgetIdAsync, legacyAdmin: true);
        }
        if (_config.Enterprise && !publicListener)
        {
            if (master.Account is AccountService privateAccount)
                MapLegacyAdmin(privateAccount);
            return;
        }
        Map("/v1/meta", get, c =>
        {
            bool accountAuth = _config.AccountPublicKey.Length > 0;
            bool accessKey = !accountAuth && _config.AccessKey.Length > 0;
            return Json(c, new MetaResponse(master.Account is not null, accountAuth, accessKey,
                !accountAuth && !accessKey, _config.TicketTtl, AccountService.EnrollmentTtl,
                _config.Enterprise ? "enterprise" : null, _config.Enterprise ? _config.DeploymentId : null,
                _config.Enterprise ? true : null,
                _config.Enterprise ? Convert.ToHexString(_config.AccountPublicKey).ToLowerInvariant() : null));
        });

        if (master.Account is not AccountService account)
        {
            return;
        }

        Map("/healthz", get, c => Json(c, new HealthResponse(true, DateTimeOffset.UtcNow.ToUnixTimeSeconds())));
        if (!_config.Enterprise)
        {
            Map("/v1/signup", post, async c =>
            {
                using JsonDocument body = await ReadBodyAsync(c).ConfigureAwait(false);
                var request = new Credentials(Field(body, "email"), Field(body, "password"));
                (AccountUser user, string token) = account.Signup(request.Email, request.Password);
                Record(c, "signup", user.Email, "account created");
                await Json(c, new SessionResponse(token, account.PublicUser(user)), 201).ConfigureAwait(false);
            });
        }
        Map("/v1/login", post, c => LoginAsync(c, account));
        Map("/v1/logout", post, c =>
        {
            account.Logout(BearerToken(c));
            return Ok(c);
        });
        Map("/v1/me", get, c => Json(c, new UserResponse(account.PublicUser(RequireUser(c, account)))));
        Map("/v1/enrollments", post, async c =>
        {
            AccountUser user = RequireUser(c, account);
            using JsonDocument body = await ReadBodyAsync(c).ConfigureAwait(false);
            var request = new EnrollmentRequest(Field(body, "name"));
            string code = account.CreateEnrollment(user.Id, request.Name);
            await Json(c, new EnrollmentResponse(code, AccountService.EnrollmentTtl), 201).ConfigureAwait(false);
        });
        Map("/v1/claim", post, async c =>
        {
            using JsonDocument body = await ReadBodyAsync(c).ConfigureAwait(false);
            byte[] hostKey = HostKey(body);
            var request = new ClaimRequest(Field(body, "code"), Field(body, "device_id"), hostKey);
            await Json(c, account.Claim(request.Code, request.HostKey, request.DeviceId), 201).ConfigureAwait(false);
        });
        Map("/v1/devices/refresh", post, async c =>
        {
            using JsonDocument body = await ReadBodyAsync(c).ConfigureAwait(false);
            byte[] hostKey = HostKey(body);
            var request = new RefreshRequest(Field(body, "device_id"), Field(body, "refresh_token"), hostKey);
            await Json(c, account.RefreshCert(request.DeviceId, request.RefreshToken, request.HostKey))
                .ConfigureAwait(false);
        });
        Task Devices(HttpContext c) => Json(c, new DevicesResponse(account.DevicesFor(RequireUser(c, account).Id)));
        Map("/v1/devices", get, Devices);
        Map("/v1/addressbook", get, Devices);
        Map("/v1/devices/{deviceId}", delete, c =>
        {
            AccountUser user = RequireUser(c, account);
            string id = Route(c, "deviceId");
            account.DeleteDeviceForOwner(user.Id, id);
            master.ForgetId(id);
            Record(c, "device_delete", user.Email, "device " + id);
            return Ok(c);
        }, hideOtherMethods: true);
        Map("/v1/devices/{deviceId}/ticket", post,
            c => Json(c, account.TicketFor(RequireUser(c, account).Id, Route(c, "deviceId"))));
        Map("/v1/devices/{deviceId}/share", post, async c =>
        {
            AccountUser user = RequireUser(c, account);
            using JsonDocument body = await ReadBodyAsync(c).ConfigureAwait(false);
            string permission = Field(body, "permission");
            var request = new ShareRequest(Field(body, "email"), permission.Length == 0 ? "control" : permission);
            account.Share(user.Id, Route(c, "deviceId"), request.Email, request.Permission);
            await Ok(c).ConfigureAwait(false);
        });
        if (!publicListener)
            MapLegacyAdmin(account);

        void MapLegacyAdmin(AccountService account)
        {
            Map("/v1/admin/users", get, Admin(c => Json(c, account.AdminSnapshot())));
            Map("/v1/admin/stats", get, Admin(c => Json(c, account.Stats())));
            Map("/v1/admin/users/{userId}/{action?}", post, Admin(c => SetUserAsync(c, account)), hideOtherMethods: true);
            Map("/v1/admin/devices/{deviceId}", delete, Admin(c =>
            {
                string id = Route(c, "deviceId");
                account.DeleteDevice(id);
                master.ForgetId(id);
                return AdminOk(c, "delete-device " + id);
            }), hideOtherMethods: true);
            Map("/v1/admin/shares/{deviceId}/{userId}", delete, Admin(c =>
            {
                string deviceId = Route(c, "deviceId"), userId = Route(c, "userId");
                account.RemoveShare(deviceId, userId);
                return AdminOk(c, $"remove-share {deviceId}/{userId}");
            }), hideOtherMethods: true);
        }
    }

    private static bool ExactPath(HttpContext context, string[] template)
    {
        // Endpoint routing is case-insensitive and ignores a trailing slash.
        string[] actual = (context.Request.Path.Value ?? "/").Split('/');
        if (actual.Length != template.Length)
        {
            return false;
        }
        for (int i = 0; i < template.Length; i++)
        {
            bool match = template[i] switch
            {
                "{deviceId}" => Protocol.ValidId(actual[i]),
                "{userId}" => AccountService.ValidUserId(actual[i]),
                "{action?}" => true,
                _ => actual[i] == template[i],
            };
            if (!match)
            {
                return false;
            }
        }
        return true;
    }

    private async Task HandleErrorsAsync(HttpContext context, RequestDelegate next)
    {
        context.Response.Headers["X-Content-Type-Options"] = "nosniff";
        context.Response.Headers["X-Frame-Options"] = "DENY";
        context.Response.Headers["Referrer-Policy"] = "no-referrer";
        context.Response.Headers["Content-Security-Policy"] =
            "default-src 'self'; style-src 'self'; script-src 'self'; img-src 'self' data:; " +
            "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'";

        string path = context.Request.Path.Value ?? "/";
        try
        {
            await next(context).ConfigureAwait(false);
        }
        catch (AccountException error)
        {
            await Json(context, new ErrorResponse(error.Code, error.Message), error.Status).ConfigureAwait(false);
        }
        catch (Exception error) when (error is not OperationCanceledException && master.Account is not null &&
            (path == "/healthz" || (path != "/v1/meta" && path.StartsWith("/v1/", StringComparison.Ordinal))))
        {
            Log.Error("account request failed", ("path", path), ("error", error.Message));
            if (!context.Response.HasStarted)
            {
                await Json(context, new ErrorResponse("internal", "服务器内部错误"), 500).ConfigureAwait(false);
            }
        }
    }

    private async Task ForgetIdAsync(HttpContext context)
    {
        using JsonDocument body = await ReadBodyAsync(context, limit: 4096).ConfigureAwait(false);
        var request = new ForgetIdRequest(Field(body, "id"));
        if (!Protocol.ValidId(request.Id))
        {
            await Text(context, 400, "bad request\n").ConfigureAwait(false);
            return;
        }
        if (!master.ForgetId(request.Id))
        {
            await Text(context, 404, "id is not bound\n").ConfigureAwait(false);
            return;
        }
        await AdminOk(context, "forget-id " + request.Id).ConfigureAwait(false);
    }

    private async Task LoginAsync(HttpContext context, AccountService account)
    {
        using JsonDocument body = await ReadBodyAsync(context).ConfigureAwait(false);
        string email = Field(body, "email").Trim().ToLowerInvariant();
        string remote = HttpAudit.RequestHost(context);
        DateTimeOffset now = DateTimeOffset.UtcNow;
        TimeSpan wait = master.Logins.RetryAfter(email, remote, now);
        if (wait > TimeSpan.Zero)
        {
            Record(context, "login_blocked", email, "attempt while blocked", quiet: true);
            throw RateLimited(context, wait);
        }
        try
        {
            var request = new Credentials(email, Field(body, "password"));
            (AccountUser user, string token) = account.Login(request.Email, request.Password);
            master.Logins.Success(email);
            Record(context, "login_ok", user.Email, "session issued");
            await Json(context, new SessionResponse(token, account.PublicUser(user))).ConfigureAwait(false);
        }
        catch (AccountException error)
        {
            if (error.Status == 401)
            {
                TimeSpan block = master.Logins.Failure(email, remote, now);
                if (block > TimeSpan.Zero)
                {
                    Record(context, "login_blocked", email, "too many failures");
                    throw RateLimited(context, block);
                }
            }
            Record(context, "login_fail", email, error.Code, quiet: true);
            throw;
        }
    }

    private async Task SetUserAsync(HttpContext context, AccountService account)
    {
        string id = Route(context, "userId"), action = Route(context, "action");
        using JsonDocument body = await ReadBodyAsync(context).ConfigureAwait(false);
        if (action is not ("plan" or "status" or "password"))
        {
            await NotFound(context).ConfigureAwait(false);
            return;
        }
        var request = new UserChangeRequest(Field(body, action));
        string detail;
        switch (action)
        {
            case "plan":
                account.SetPlan(id, request.Value);
                detail = $"plan {id}={request.Value}";
                break;
            case "status":
                account.SetStatus(id, request.Value);
                detail = $"status {id}={request.Value}";
                break;
            default:
                account.SetPassword(id, request.Value);
                detail = "reset-password " + id;
                break;
        }
        await AdminOk(context, detail).ConfigureAwait(false);
    }

    private bool AdminAllowed(HttpContext context)
    {
        if (_config.AdminKey.Length == 0)
        {
            return HttpAudit.RemoteIsLoopback(HttpAudit.RequestHost(context));
        }
        string key = BearerToken(context);
        if (key.Length == 0)
        {
            key = context.Request.Headers["X-Admin-Key"].ToString();
        }
        return CryptographicOperations.FixedTimeEquals(Encoding.UTF8.GetBytes(key), Encoding.UTF8.GetBytes(_config.AdminKey));
    }

    private RequestDelegate Admin(RequestDelegate handler) => context =>
        AdminAllowed(context) ? handler(context) : throw new AccountException(403, "forbidden", "管理员密钥无效");

    private static AccountUser RequireUser(HttpContext context, AccountService account)
    {
        (AccountUser user, bool ok) = account.UserForToken(BearerToken(context));
        return ok ? user : throw new AccountException(401, "unauthorized", "请先登录");
    }

    private static string BearerToken(HttpContext context)
    {
        string header = context.Request.Headers.Authorization.ToString();
        return header.StartsWith("Bearer ", StringComparison.OrdinalIgnoreCase) ? header["Bearer ".Length..].Trim() : "";
    }

    private static AccountException RateLimited(HttpContext context, TimeSpan wait)
    {
        context.Response.Headers.RetryAfter = HttpAudit.RetryAfterHeader(wait);
        return new AccountException(429, "rate_limited", "尝试过于频繁，请稍后再试");
    }

    private Task AdminOk(HttpContext context, string detail)
    {
        Record(context, "admin", "admin", detail);
        return Ok(context);
    }

    private void Record(HttpContext context, string kind, string actor, string detail, bool quiet = false)
    {
        var audit = new AuditEvent { Kind = kind, Actor = actor, Detail = detail, Remote = HttpAudit.RequestHost(context) };
        if (quiet)
        {
            master.Audit.Add(audit);
        }
        else
        {
            master.Audit.Record(audit);
        }
    }

    private static string Route(HttpContext context, string key) => context.Request.RouteValues[key] as string ?? "";

    private static string Field(JsonDocument body, string key) =>
        body.RootElement.TryGetProperty(key, out JsonElement value) && value.ValueKind == JsonValueKind.String
            ? value.GetString() ?? "" : "";

    private static byte[] HostKey(JsonDocument body)
    {
        try
        {
            return Convert.FromBase64String(Field(body, "host_key"));
        }
        catch (FormatException)
        {
            throw new AccountException(400, "bad_host_key", "主机公钥不是 base64");
        }
    }

    // Bodies were accepted regardless of Content-Type, with case-sensitive string fields and explicit size limits.
    private static async Task<JsonDocument> ReadBodyAsync(HttpContext context, int limit = AccountService.MaxBody)
    {
        if (context.Request.ContentLength is > AccountService.MaxBody)
        {
            throw new AccountException(400, "bad_request", "请求体过大或为空");
        }
        byte[] buffer = new byte[limit + 1];
        int total = await context.Request.Body.ReadAtLeastAsync(buffer, buffer.Length, throwOnEndOfStream: false)
            .ConfigureAwait(false);
        if (total == 0 || total > limit)
        {
            throw new AccountException(400, "bad_request", "请求体过大或为空");
        }
        try
        {
            JsonDocument body = JsonDocument.Parse(buffer.AsMemory(0, total));
            if (body.RootElement.ValueKind == JsonValueKind.Object)
            {
                return body;
            }
            body.Dispose();
        }
        catch (JsonException)
        {
        }
        throw new AccountException(400, "bad_json", "请求体不是 JSON");
    }

    private static Task NotFound(HttpContext context)
    {
        context.Response.StatusCode = 404;
        return Task.CompletedTask;
    }

    private static Task Asset(HttpContext context, byte[] content, string type)
    {
        context.Response.ContentType = type;
        context.Response.Headers.CacheControl = "no-store";
        return context.Response.Body.WriteAsync(content).AsTask();
    }

    private static Task Ok(HttpContext context) => Json(context, new OkResponse(true));

    private static Task Json<T>(HttpContext context, T value, int status = 200)
    {
        context.Response.Headers.CacheControl = "no-store";
        context.Response.StatusCode = status;
        context.Response.ContentType = "application/json; charset=utf-8";
        return context.Response.WriteAsync(JsonSerializer.Serialize(value, JsonOptions));
    }

    private static Task Text(HttpContext context, int status, string text)
    {
        context.Response.StatusCode = status;
        context.Response.ContentType = "text/plain; charset=utf-8";
        return context.Response.WriteAsync(text);
    }

    private sealed record Credentials(string Email, string Password);
    private sealed record EnrollmentRequest(string Name);
    private sealed record ClaimRequest(string Code, string DeviceId, byte[] HostKey);
    private sealed record RefreshRequest(string DeviceId, string RefreshToken, byte[] HostKey);
    private sealed record ShareRequest(string Email, string Permission);
    private sealed record UserChangeRequest(string Value);
    private sealed record ForgetIdRequest(string Id);

    private sealed record MetaResponse(bool Account,
        [property: JsonPropertyName("account_auth")] bool AccountAuth,
        [property: JsonPropertyName("access_key")] bool AccessKey, bool Open,
        [property: JsonPropertyName("ticket_ttl")] int TicketTtl,
        [property: JsonPropertyName("enrollment_ttl")] int EnrollmentTtl,
        [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string? Mode,
        [property: JsonPropertyName("deployment_id"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
            string? DeploymentId,
        [property: JsonPropertyName("account_required"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
            bool? AccountRequired,
        [property: JsonPropertyName("issuer_key"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
            string? IssuerKey);
    private sealed record OkResponse(bool Ok);
    private sealed record HealthResponse(bool Ok, long Time);
    private sealed record ErrorResponse(string Error, string Message);
    private sealed record AuditResponse(List<AuditEvent> Events);
    private sealed record SessionResponse(string Token, AccountPublicUser User);
    private sealed record UserResponse(AccountPublicUser User);
    private sealed record EnrollmentResponse(string Code, [property: JsonPropertyName("expires_in")] int ExpiresIn);
    private sealed record DevicesResponse(List<AccountDeviceView> Devices);
}
