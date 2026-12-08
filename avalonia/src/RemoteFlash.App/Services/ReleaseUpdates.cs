using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace RemoteFlash.App.Services;

internal sealed record AvailableRelease(Version Version, Uri Page, Uri? Installer, Uri? Checksum);

internal static class ReleaseUpdates
{
    private const string Repository = "https://github.com/zekexiao/remoteflash/releases";
    private const string Latest = "https://api.github.com/repos/zekexiao/remoteflash/releases/latest";
    private static HttpClient CreateClient(HttpProxyOptions proxy)
    {
        var http = new HttpClient(proxy.CreateHandler()) { MaxResponseContentBufferSize = 1024 * 1024 };
        http.DefaultRequestHeaders.UserAgent.ParseAdd("RemoteFlash");
        return http;
    }

    internal static AvailableRelease? Select(string json, string currentVersion, bool windowsX64)
    {
        using var document = JsonDocument.Parse(json);
        var root = document.RootElement;
        if (root.GetProperty("draft").GetBoolean() || root.GetProperty("prerelease").GetBoolean())
            return null;
        var tag = root.GetProperty("tag_name").GetString();
        if (tag is null || !tag.StartsWith('v') ||
            !TryParseVersion(tag[1..], out var version) ||
            !TryParseVersion(currentVersion, out var current) || version <= current)
            return null;

        var page = new Uri($"{Repository}/tag/{tag}");
        if (windowsX64)
        {
            var name = $"remoteflash-{version}-setup.exe";
            var checksum = name + ".sha256";
            var uploaded = root.GetProperty("assets").EnumerateArray()
                .Where(asset => asset.GetProperty("state").GetString() == "uploaded")
                .Select(asset => asset.GetProperty("name").GetString())
                .ToHashSet(StringComparer.Ordinal);
            if (uploaded.Contains(name) && uploaded.Contains(checksum))
                return new AvailableRelease(version, page, new Uri($"{Repository}/download/{tag}/{name}"),
                    new Uri($"{Repository}/download/{tag}/{checksum}"));
        }
        return new AvailableRelease(version, page, null, null);
    }

    private static bool TryParseVersion(string text, out Version version)
    {
        if (Regex.IsMatch(text, @"\A(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\z") &&
            Version.TryParse(text, out var parsed))
        {
            version = parsed;
            return true;
        }
        version = new Version(0, 0, 0);
        return false;
    }

    internal static async Task<AvailableRelease?> CheckAsync(string currentVersion, bool windowsX64, HttpProxyOptions proxy,
        CancellationToken cancellation)
    {
        using var http = CreateClient(proxy);
        using var response = await http.GetAsync(Latest, cancellation).ConfigureAwait(false);
        if (response.StatusCode == HttpStatusCode.NotFound)
            return null;
        response.EnsureSuccessStatusCode();
        var json = await response.Content.ReadAsStringAsync(cancellation).ConfigureAwait(false);
        return Select(json, currentVersion, windowsX64);
    }

    internal static async Task LaunchInstallerAsync(AvailableRelease update, HttpProxyOptions proxy)
    {
        using var http = CreateClient(proxy);
        await LaunchInstallerAsync(update, http, startInfo =>
        {
            using var setup = Process.Start(startInfo) ?? throw new InvalidOperationException();
        }).ConfigureAwait(false);
    }

    internal static async Task LaunchInstallerAsync(AvailableRelease update, HttpClient http,
        Action<ProcessStartInfo> launch)
    {
        if (update.Installer is null || update.Checksum is null)
            throw new InvalidOperationException();

        using var timeout = new CancellationTokenSource(TimeSpan.FromMinutes(10));
        var cancellation = timeout.Token;
        var checksum = await http.GetStringAsync(update.Checksum, cancellation).ConfigureAwait(false);
        var filename = Path.GetFileName(update.Installer.AbsolutePath);
        var checksumPattern = $@"\A([0-9a-fA-F]{{64}})  {Regex.Escape(filename)}\s*\z";
        var match = Regex.Match(checksum, checksumPattern, RegexOptions.CultureInvariant);
        if (!match.Success)
            throw new InvalidDataException();

        var directory = Directory.CreateTempSubdirectory("remoteflash-update-");
        var path = Path.Combine(directory.FullName, filename);
        try
        {
            using var response = await http.GetAsync(update.Installer, HttpCompletionOption.ResponseHeadersRead,
                cancellation).ConfigureAwait(false);
            response.EnsureSuccessStatusCode();
            await using (var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None,
                             bufferSize: 81920, useAsync: true))
                await response.Content.CopyToAsync(output, cancellation).ConfigureAwait(false);

            byte[] actual;
            await using (var installer = File.OpenRead(path))
                actual = await SHA256.HashDataAsync(installer, cancellation).ConfigureAwait(false);
            if (!actual.AsSpan().SequenceEqual(Convert.FromHexString(match.Groups[1].Value)))
                throw new InvalidDataException();

            launch(new ProcessStartInfo(path)
            {
                UseShellExecute = true,
                WorkingDirectory = directory.FullName
            });
        }
        catch
        {
            try { directory.Delete(recursive: true); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            throw;
        }
    }
}
