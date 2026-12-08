namespace RemoteFlash.Native;

public sealed record SessionRuntimeDetails(
    string LocalIp,
    string RemoteIp,
    string HostIp,
    string HostVersion,
    string HostCapture,
    string HostEncoder,
    string LocalDecoder,
    string LocalCodec)
{
    public static SessionRuntimeDetails Empty { get; } = new("", "", "", "", "", "", "", "");

    public static SessionRuntimeDetails Parse(string? text)
    {
        if (string.IsNullOrWhiteSpace(text))
            return Empty;

        string localIp = "";
        string remoteIp = "";
        string hostIp = "";
        string hostVersion = "";
        string hostCapture = "";
        string hostEncoder = "";
        string localDecoder = "";
        string localCodec = "";

        foreach (var rawLine in text.Split('\n'))
        {
            var line = rawLine.Trim();
            var eq = line.IndexOf('=');
            if (eq <= 0)
                continue;
            var key = line[..eq];
            var value = line[(eq + 1)..];
            switch (key)
            {
                case "local_ip": localIp = value; break;
                case "remote_ip": remoteIp = value; break;
                case "host_ip": hostIp = value; break;
                case "host_version": hostVersion = value; break;
                case "host_capture": hostCapture = value; break;
                case "host_encoder": hostEncoder = value; break;
                case "local_decoder": localDecoder = value; break;
                case "local_codec": localCodec = value; break;
            }
        }

        return new SessionRuntimeDetails(
            localIp, remoteIp, hostIp, hostVersion, hostCapture, hostEncoder, localDecoder, localCodec);
    }
}
