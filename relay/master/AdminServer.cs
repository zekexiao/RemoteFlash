// Admin console, relay admin API and the built-in account control plane. The
// same listener serves the static page, /api/* and /v1/*: put it behind an
// HTTPS reverse proxy in production, because the data plane never calls it.

using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.Logging;

namespace Remoteflash.Master;

public sealed class AdminServer
{
    private static readonly byte[] AdminPage = LoadResource("admin.html");
    private static readonly byte[] AdminCss = LoadResource("admin.css");
    private static readonly byte[] AdminJs = LoadResource("admin.js");

    private readonly Master _master;
    private readonly Config _config;
    private WebApplication? _app;

    public AdminServer(Master master)
    {
        _master = master;
        _config = master.Config;
    }

    private static byte[] LoadResource(string name)
    {
        var assembly = typeof(AdminServer).Assembly;
        using Stream? stream = assembly.GetManifestResourceStream(name);
        if (stream is null)
        {
            throw new InvalidOperationException($"{name} is missing from the assembly");
        }
        using var memory = new MemoryStream();
        stream.CopyTo(memory);
        return memory.ToArray();
    }

    public async Task StartAsync(CancellationToken cancellationToken)
    {
        if (_config.AdminAddr.Length == 0)
        {
            return;
        }
        IPEndPoint endpoint;
        try
        {
            endpoint = Config.ResolveAdminEndpoint(_config.AdminAddr);
        }
        catch (Exception error)
        {
            throw new InvalidOperationException($"invalid admin address \"{_config.AdminAddr}\": {error.Message}", error);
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
        app.Run(HandleAsync);
        await app.StartAsync(cancellationToken).ConfigureAwait(false);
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

    // ------------------------------------------------------------------ routing

    private async Task HandleAsync(HttpContext context)
    {
        context.Response.Headers["X-Content-Type-Options"] = "nosniff";
        context.Response.Headers["X-Frame-Options"] = "DENY";
        context.Response.Headers["Referrer-Policy"] = "no-referrer";
        context.Response.Headers["Content-Security-Policy"] =
            "default-src 'self'; style-src 'self'; script-src 'self'; img-src 'self' data:; " +
            "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'";

        string path = context.Request.Path.Value ?? "/";
        if (path == "/" || path == "/admin.css" || path == "/admin.js")
        {
            (byte[] content, string type) = path switch
            {
                "/admin.css" => (AdminCss, "text/css; charset=utf-8"),
                "/admin.js" => (AdminJs, "text/javascript; charset=utf-8"),
                _ => (AdminPage, "text/html; charset=utf-8"),
            };
            context.Response.StatusCode = 200;
            context.Response.ContentType = type;
            context.Response.Headers.CacheControl = "no-store";
            await context.Response.Body.WriteAsync(content).ConfigureAwait(false);
            return;
        }
        if (path == "/v1/meta")
        {
            if (!HttpMethods.IsGet(context.Request.Method))
            {
                await MethodNotAllowedAsync(context).ConfigureAwait(false);
                return;
            }
            bool accountPlane = _master.Account is not null;
            bool accountAuth = _config.AccountPublicKey.Length > 0;
            bool accessKey = !accountAuth && _config.AccessKey.Length > 0;
            context.Response.Headers.CacheControl = "no-store";
            await WriteJsonAsync(context, 200, new
            {
                account = accountPlane,
                account_auth = accountAuth,
                access_key = accessKey,
                open = !accountAuth && !accessKey,
                ticket_ttl = _config.TicketTtl,
                enrollment_ttl = AccountService.EnrollmentTtl,
            }).ConfigureAwait(false);
            return;
        }
        if (path == "/api/status")
        {
            if (!AdminAllowed(context))
            {
                await WriteTextAsync(context, 401, "unauthorized\n").ConfigureAwait(false);
                return;
            }
            await WriteJsonAsync(context, 200, _master.Status()).ConfigureAwait(false);
            return;
        }
        if (path == "/api/forget-id")
        {
            if (!AdminAllowed(context))
            {
                await WriteTextAsync(context, 401, "unauthorized\n").ConfigureAwait(false);
                return;
            }
            if (!HttpMethods.IsPost(context.Request.Method))
            {
                await WriteTextAsync(context, 405, "method not allowed\n").ConfigureAwait(false);
                return;
            }
            string? id = null;
            using JsonDocument? document = await ReadJsonAsync(context, limit: 4096).ConfigureAwait(false);
            if (document is null)
            {
                return;
            }
            id = JsonString(document.RootElement, "id");
            if (!Protocol.ValidId(id))
            {
                await WriteTextAsync(context, 400, "bad request\n").ConfigureAwait(false);
                return;
            }
            if (!_master.ForgetId(id!))
            {
                await WriteTextAsync(context, 404, "id is not bound\n").ConfigureAwait(false);
                return;
            }
            _master.Audit.Record(new AuditEvent
            {
                Kind = "admin",
                Actor = "admin",
                Detail = "forget-id " + id,
                Remote = HttpAudit.RequestHost(context),
            });
            await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
            return;
        }
        if (path == "/api/audit")
        {
            if (!AdminAllowed(context))
            {
                await WriteTextAsync(context, 401, "unauthorized\n").ConfigureAwait(false);
                return;
            }
            if (!HttpMethods.IsGet(context.Request.Method))
            {
                await WriteTextAsync(context, 405, "method not allowed\n").ConfigureAwait(false);
                return;
            }
            int limit = 100;
            if (int.TryParse(context.Request.Query["limit"], out int requested))
            {
                limit = Math.Clamp(requested, 1, 500);
            }
            await WriteJsonAsync(context, 200, new { events = _master.Audit.Recent(limit) }).ConfigureAwait(false);
            return;
        }

        if (_master.Account is not null && (path == "/healthz" || path.StartsWith("/v1/", StringComparison.Ordinal)))
        {
            try
            {
                await HandleAccountAsync(context, path).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                throw;
            }
            catch (Exception error)
            {
                // Anything the account service did not classify is a server
                // error, not a client error; never leak the exception text.
                Log.Error("account request failed", ("path", path), ("error", error.Message));
                if (!context.Response.HasStarted)
                {
                    await WriteJsonAsync(context, 500, new
                    {
                        error = "internal",
                        message = "服务器内部错误",
                    }).ConfigureAwait(false);
                }
            }
            return;
        }

        context.Response.StatusCode = 404;
    }

    private bool AdminAllowed(HttpContext context)
    {
        if (_config.AdminKey.Length == 0)
        {
            return HttpAudit.RemoteIsLoopback(HttpAudit.RequestHost(context));
        }
        string key = "";
        string header = context.Request.Headers.Authorization.ToString();
        if (header.StartsWith("Bearer ", StringComparison.OrdinalIgnoreCase))
        {
            key = header["Bearer ".Length..].Trim();
        }
        if (key.Length == 0)
        {
            key = context.Request.Headers["X-Admin-Key"].ToString();
        }
        return FixedTimeEquals(key, _config.AdminKey);
    }

    private static bool FixedTimeEquals(string left, string right)
    {
        byte[] leftBytes = Encoding.UTF8.GetBytes(left);
        byte[] rightBytes = Encoding.UTF8.GetBytes(right);
        return leftBytes.Length == rightBytes.Length &&
               CryptographicOperations.FixedTimeEquals(leftBytes, rightBytes);
    }

    // --------------------------------------------------------- account control

    private async Task HandleAccountAsync(HttpContext context, string path)
    {
        AccountService account = _master.Account!;
        if (path == "/healthz")
        {
            if (!HttpMethods.IsGet(context.Request.Method))
            {
                await MethodNotAllowedAsync(context).ConfigureAwait(false);
                return;
            }
            await WriteJsonAsync(context, 200, new
            {
                ok = true,
                time = DateTimeOffset.UtcNow.ToUnixTimeSeconds(),
            }).ConfigureAwait(false);
            return;
        }

        switch (path)
        {
            case "/v1/signup":
            {
                if (!HttpMethods.IsPost(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                if (body is null)
                {
                    return;
                }
                try
                {
                    (AccountUser user, string token) = account.Signup(
                        JsonString(body.RootElement, "email"),
                        JsonString(body.RootElement, "password"));
                    _master.Audit.Record(new AuditEvent
                    {
                        Kind = "signup",
                        Actor = user.Email,
                        Detail = "account created",
                        Remote = HttpAudit.RequestHost(context),
                    });
                    await WriteJsonAsync(context, 201, new
                    {
                        token,
                        user = account.PublicUser(user),
                    }).ConfigureAwait(false);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                }
                return;
            }

            case "/v1/login":
            {
                if (!HttpMethods.IsPost(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                if (body is null)
                {
                    return;
                }
                string email = JsonString(body.RootElement, "email").Trim().ToLowerInvariant();
                string remote = HttpAudit.RequestHost(context);
                DateTimeOffset now = DateTimeOffset.UtcNow;
                TimeSpan wait = _master.Logins.RetryAfter(email, remote, now);
                if (wait > TimeSpan.Zero)
                {
                    context.Response.Headers.RetryAfter = HttpAudit.RetryAfterHeader(wait);
                    _master.Audit.Add(new AuditEvent
                    {
                        Kind = "login_blocked",
                        Actor = email,
                        Detail = "attempt while blocked",
                        Remote = remote,
                    });
                    await WriteAccountErrorAsync(context,
                        new AccountException(429, "rate_limited", "尝试过于频繁，请稍后再试")).ConfigureAwait(false);
                    return;
                }
                try
                {
                    (AccountUser user, string token) = account.Login(email,
                        JsonString(body.RootElement, "password"));
                    _master.Logins.Success(email);
                    _master.Audit.Record(new AuditEvent
                    {
                        Kind = "login_ok",
                        Actor = user.Email,
                        Detail = "session issued",
                        Remote = remote,
                    });
                    await WriteJsonAsync(context, 200, new
                    {
                        token,
                        user = account.PublicUser(user),
                    }).ConfigureAwait(false);
                }
                catch (AccountException error)
                {
                    if (error.Status == 401)
                    {
                        TimeSpan block = _master.Logins.Failure(email, remote, now);
                        if (block > TimeSpan.Zero)
                        {
                            context.Response.Headers.RetryAfter = HttpAudit.RetryAfterHeader(block);
                            _master.Audit.Record(new AuditEvent
                            {
                                Kind = "login_blocked",
                                Actor = email,
                                Detail = "too many failures",
                                Remote = remote,
                            });
                            await WriteAccountErrorAsync(context,
                                new AccountException(429, "rate_limited", "尝试过于频繁，请稍后再试")).ConfigureAwait(false);
                            return;
                        }
                    }
                    _master.Audit.Add(new AuditEvent
                    {
                        Kind = "login_fail",
                        Actor = email,
                        Detail = error.Code,
                        Remote = remote,
                    });
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                }
                return;
            }

            case "/v1/logout":
            {
                if (!HttpMethods.IsPost(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                try
                {
                    account.Logout(BearerToken(context));
                    await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                }
                return;
            }

            case "/v1/me":
            {
                if (!HttpMethods.IsGet(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                (bool ok, AccountUser user) = await RequireUserAsync(context, account);
                if (!ok)
                {
                    return;
                }
                await WriteJsonAsync(context, 200, new { user = account.PublicUser(user) }).ConfigureAwait(false);
                return;
            }

            case "/v1/enrollments":
            {
                if (!HttpMethods.IsPost(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                (bool ok, AccountUser user) = await RequireUserAsync(context, account);
                if (!ok)
                {
                    return;
                }
                using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                if (body is null)
                {
                    return;
                }
                try
                {
                    string code = account.CreateEnrollment(user.Id, JsonString(body.RootElement, "name"));
                    await WriteJsonAsync(context, 201, new
                    {
                        code,
                        expires_in = AccountService.EnrollmentTtl,
                    }).ConfigureAwait(false);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                }
                return;
            }

            case "/v1/claim":
            {
                if (!HttpMethods.IsPost(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                if (body is null)
                {
                    return;
                }
                if (!TryDecodeHostKey(JsonString(body.RootElement, "host_key"), out byte[]? hostKey))
                {
                    await WriteAccountErrorAsync(context,
                        new AccountException(400, "bad_host_key", "主机公钥不是 base64")).ConfigureAwait(false);
                    return;
                }
                try
                {
                    AccountClaim claim = account.Claim(
                        JsonString(body.RootElement, "code"),
                        hostKey!,
                        JsonString(body.RootElement, "device_id"));
                    await WriteJsonAsync(context, 201, claim).ConfigureAwait(false);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                }
                return;
            }

            case "/v1/devices/refresh":
            {
                if (!HttpMethods.IsPost(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                if (body is null)
                {
                    return;
                }
                if (!TryDecodeHostKey(JsonString(body.RootElement, "host_key"), out byte[]? hostKey))
                {
                    await WriteAccountErrorAsync(context,
                        new AccountException(400, "bad_host_key", "主机公钥不是 base64")).ConfigureAwait(false);
                    return;
                }
                try
                {
                    AccountRefreshResult result = account.RefreshCert(
                        JsonString(body.RootElement, "device_id"),
                        JsonString(body.RootElement, "refresh_token"),
                        hostKey!);
                    await WriteJsonAsync(context, 200, result).ConfigureAwait(false);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                }
                return;
            }

            case "/v1/devices":
            case "/v1/addressbook":
            {
                if (!HttpMethods.IsGet(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                (bool ok, AccountUser user) = await RequireUserAsync(context, account);
                if (!ok)
                {
                    return;
                }
                await WriteJsonAsync(context, 200, new
                {
                    devices = account.DevicesFor(user.Id),
                }).ConfigureAwait(false);
                return;
            }

            case "/v1/admin/users":
            {
                if (!HttpMethods.IsGet(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                if (!await RequireAdminAsync(context))
                {
                    return;
                }
                await WriteJsonAsync(context, 200, account.AdminSnapshot()).ConfigureAwait(false);
                return;
            }

            case "/v1/admin/stats":
            {
                if (!HttpMethods.IsGet(context.Request.Method))
                {
                    await MethodNotAllowedAsync(context).ConfigureAwait(false);
                    return;
                }
                if (!await RequireAdminAsync(context))
                {
                    return;
                }
                await WriteJsonAsync(context, 200, account.Stats()).ConfigureAwait(false);
                return;
            }
        }

        if (path.StartsWith("/v1/devices/", StringComparison.Ordinal))
        {
            string[] parts = path["/v1/devices/".Length..].Split('/');
            if (parts.Length == 1 && Protocol.ValidId(parts[0]) &&
                HttpMethods.IsDelete(context.Request.Method))
            {
                (bool ok, AccountUser user) = await RequireUserAsync(context, account).ConfigureAwait(false);
                if (!ok)
                {
                    return;
                }
                try
                {
                    account.DeleteDeviceForOwner(user.Id, parts[0]);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                    return;
                }
                // The relay binding is a separate registry; dropping it here
                // keeps "unregister this computer" from leaving a stale id.
                _master.ForgetId(parts[0]);
                _master.Audit.Record(new AuditEvent
                {
                    Kind = "device_delete",
                    Actor = user.Email,
                    Detail = "device " + parts[0],
                    Remote = HttpAudit.RequestHost(context),
                });
                await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
                return;
            }
            if (parts.Length == 2 && Protocol.ValidId(parts[0]))
            {
                switch (parts[1])
                {
                    case "ticket":
                    {
                        if (!HttpMethods.IsPost(context.Request.Method))
                        {
                            await MethodNotAllowedAsync(context).ConfigureAwait(false);
                            return;
                        }
                        (bool ok, AccountUser user) = await RequireUserAsync(context, account);
                        if (!ok)
                        {
                            return;
                        }
                        try
                        {
                            AccountTicketResult result = account.TicketFor(user.Id, parts[0]);
                            await WriteJsonAsync(context, 200, result).ConfigureAwait(false);
                        }
                        catch (AccountException error)
                        {
                            await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                        }
                        return;
                    }
                    case "share":
                    {
                        if (!HttpMethods.IsPost(context.Request.Method))
                        {
                            await MethodNotAllowedAsync(context).ConfigureAwait(false);
                            return;
                        }
                        (bool ok, AccountUser user) = await RequireUserAsync(context, account);
                        if (!ok)
                        {
                            return;
                        }
                        using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                        if (body is null)
                        {
                            return;
                        }
                        string permission = JsonString(body.RootElement, "permission");
                        if (permission.Length == 0)
                        {
                            permission = "control";
                        }
                        try
                        {
                            account.Share(user.Id, parts[0], JsonString(body.RootElement, "email"), permission);
                            await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
                        }
                        catch (AccountException error)
                        {
                            await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                        }
                        return;
                    }
                }
            }
        }

        if (path.StartsWith("/v1/admin/users/", StringComparison.Ordinal))
        {
            string[] parts = path["/v1/admin/users/".Length..].Split('/');
            if (parts.Length == 2 && AccountService.ValidUserId(parts[0]) &&
                HttpMethods.IsPost(context.Request.Method))
            {
                if (!await RequireAdminAsync(context))
                {
                    return;
                }
                using JsonDocument? body = await ReadJsonAsync(context).ConfigureAwait(false);
                if (body is null)
                {
                    return;
                }
                string detail;
                try
                {
                    switch (parts[1])
                    {
                        case "plan":
                        {
                            string plan = JsonString(body.RootElement, "plan");
                            account.SetPlan(parts[0], plan);
                            detail = "plan " + parts[0] + "=" + plan;
                            break;
                        }
                        case "status":
                        {
                            string status = JsonString(body.RootElement, "status");
                            account.SetStatus(parts[0], status);
                            detail = "status " + parts[0] + "=" + status;
                            break;
                        }
                        case "password":
                        {
                            account.SetPassword(parts[0], JsonString(body.RootElement, "password"));
                            detail = "reset-password " + parts[0];
                            break;
                        }
                        default:
                            context.Response.StatusCode = 404;
                            return;
                    }
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                    return;
                }
                _master.Audit.Record(new AuditEvent
                {
                    Kind = "admin",
                    Actor = "admin",
                    Detail = detail,
                    Remote = HttpAudit.RequestHost(context),
                });
                await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
                return;
            }
        }

        if (path.StartsWith("/v1/admin/devices/", StringComparison.Ordinal))
        {
            string deviceId = path["/v1/admin/devices/".Length..];
            if (HttpMethods.IsDelete(context.Request.Method) && Protocol.ValidId(deviceId))
            {
                if (!await RequireAdminAsync(context))
                {
                    return;
                }
                try
                {
                    account.DeleteDevice(deviceId);
                    _master.ForgetId(deviceId);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                    return;
                }
                _master.Audit.Record(new AuditEvent
                {
                    Kind = "admin",
                    Actor = "admin",
                    Detail = "delete-device " + deviceId,
                    Remote = HttpAudit.RequestHost(context),
                });
                await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
                return;
            }
        }

        if (path.StartsWith("/v1/admin/shares/", StringComparison.Ordinal))
        {
            string[] parts = path["/v1/admin/shares/".Length..].Split('/');
            if (parts.Length == 2 && HttpMethods.IsDelete(context.Request.Method) &&
                Protocol.ValidId(parts[0]) && AccountService.ValidUserId(parts[1]))
            {
                if (!await RequireAdminAsync(context))
                {
                    return;
                }
                try
                {
                    account.RemoveShare(parts[0], parts[1]);
                }
                catch (AccountException error)
                {
                    await WriteAccountErrorAsync(context, error).ConfigureAwait(false);
                    return;
                }
                _master.Audit.Record(new AuditEvent
                {
                    Kind = "admin",
                    Actor = "admin",
                    Detail = "remove-share " + parts[0] + "/" + parts[1],
                    Remote = HttpAudit.RequestHost(context),
                });
                await WriteJsonAsync(context, 200, new { ok = true }).ConfigureAwait(false);
                return;
            }
        }

        context.Response.StatusCode = 404;
    }

    private async Task<(bool Ok, AccountUser User)> RequireUserAsync(HttpContext context, AccountService account)
    {
        (AccountUser found, bool ok) = account.UserForToken(BearerToken(context));
        if (!ok)
        {
            await WriteAccountErrorAsync(context,
                new AccountException(401, "unauthorized", "请先登录")).ConfigureAwait(false);
            return (false, new AccountUser());
        }
        return (true, found);
    }

    private async Task<bool> RequireAdminAsync(HttpContext context)
    {
        if (AdminAllowed(context))
        {
            return true;
        }
        await WriteAccountErrorAsync(context,
            new AccountException(403, "forbidden", "管理员密钥无效")).ConfigureAwait(false);
        return false;
    }

    private static string BearerToken(HttpContext context)
    {
        string header = context.Request.Headers.Authorization.ToString();
        if (!header.StartsWith("Bearer ", StringComparison.OrdinalIgnoreCase))
        {
            return "";
        }
        return header["Bearer ".Length..].Trim();
    }

    private static bool TryDecodeHostKey(string text, out byte[]? key)
    {
        try
        {
            key = Convert.FromBase64String(text);
            return true;
        }
        catch (FormatException)
        {
            key = null;
            return false;
        }
    }

    // ------------------------------------------------------------------ helpers

    private static string JsonString(JsonElement root, string key)
    {
        return root.ValueKind == JsonValueKind.Object &&
               root.TryGetProperty(key, out JsonElement value) &&
               value.ValueKind == JsonValueKind.String
            ? value.GetString() ?? ""
            : "";
    }

    /// <summary>
    /// Reads a JSON object body no larger than 64 KiB. Returns null after
    /// writing the error response; throws only on cancellation.
    /// </summary>
    private static async Task<JsonDocument?> ReadJsonAsync(HttpContext context, int limit = AccountService.MaxBody)
    {
        if (context.Request.ContentLength is > AccountService.MaxBody)
        {
            await WriteAccountErrorAsync(context,
                new AccountException(400, "bad_request", "请求体过大或为空")).ConfigureAwait(false);
            return null;
        }
        byte[] buffer = new byte[limit + 1];
        int total = 0;
        while (total < buffer.Length)
        {
            int read = await context.Request.Body.ReadAsync(buffer.AsMemory(total)).ConfigureAwait(false);
            if (read == 0)
            {
                break;
            }
            total += read;
        }
        if (total == 0 || total > limit)
        {
            await WriteAccountErrorAsync(context,
                new AccountException(400, "bad_request", "请求体过大或为空")).ConfigureAwait(false);
            return null;
        }
        try
        {
            JsonDocument document = JsonDocument.Parse(buffer.AsMemory(0, total));
            if (document.RootElement.ValueKind != JsonValueKind.Object)
            {
                document.Dispose();
                await WriteAccountErrorAsync(context,
                    new AccountException(400, "bad_json", "请求体不是 JSON")).ConfigureAwait(false);
                return null;
            }
            return document;
        }
        catch (JsonException)
        {
            await WriteAccountErrorAsync(context,
                new AccountException(400, "bad_json", "请求体不是 JSON")).ConfigureAwait(false);
            return null;
        }
    }

    private static async Task MethodNotAllowedAsync(HttpContext context)
    {
        await WriteJsonAsync(context, 405, new
        {
            error = "method_not_allowed",
            message = "请求方法不支持",
        }).ConfigureAwait(false);
    }

    private static async Task WriteAccountErrorAsync(HttpContext context, AccountException error)
    {
        await WriteJsonAsync(context, error.Status, new
        {
            error = error.Code,
            message = error.Message,
        }).ConfigureAwait(false);
    }

    private static async Task WriteJsonAsync(HttpContext context, int status, object value)
    {
        context.Response.StatusCode = status;
        context.Response.ContentType = "application/json; charset=utf-8";
        context.Response.Headers.CacheControl = "no-store";
        string json = JsonSerializer.Serialize(value, JsonOptions);
        await context.Response.WriteAsync(json).ConfigureAwait(false);
    }

    private static async Task WriteTextAsync(HttpContext context, int status, string text)
    {
        context.Response.StatusCode = status;
        context.Response.ContentType = "text/plain; charset=utf-8";
        await context.Response.WriteAsync(text).ConfigureAwait(false);
    }

    private static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web)
    {
        DefaultIgnoreCondition = System.Text.Json.Serialization.JsonIgnoreCondition.Never,
    };
}
