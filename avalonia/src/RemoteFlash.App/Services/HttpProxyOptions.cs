using System.Net;

namespace RemoteFlash.App.Services;

internal readonly record struct HttpProxyOptions(bool Enabled, string Address)
{
    internal static bool TryParseAddress(string address, out Uri? uri)
    {
        uri = null;
        if (string.IsNullOrWhiteSpace(address))
            return true;
        if (!Uri.TryCreate(address.Trim(), UriKind.Absolute, out var parsed) ||
            parsed.Scheme is not ("http" or "socks5") ||
            parsed.Host.Length == 0 || parsed.Port <= 0 || parsed.UserInfo.Length != 0 ||
            parsed.AbsolutePath != "/" || parsed.Query.Length != 0 || parsed.Fragment.Length != 0)
            return false;

        uri = parsed;
        return true;
    }

    internal SocketsHttpHandler CreateHandler()
    {
        if (!Enabled)
            return new SocketsHttpHandler { UseProxy = false };
        if (!TryParseAddress(Address, out var uri))
            throw new InvalidOperationException("Invalid proxy address.");

        return new SocketsHttpHandler { UseProxy = true, Proxy = uri is null ? null : new WebProxy(uri) };
    }
}
