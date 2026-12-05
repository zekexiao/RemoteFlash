namespace RemoteFlash.Native;

// Mirrors remoteflash::SessionFail in session/stream_client.h.
public enum SessionFail
{
    None = 0,
    HostKeyChanged = 1,
    VersionMismatch = 2,
    BadSignature = 3,
    Socket = 4,
    Auth = 5,
    HostKeyRejected = 6,
}

public static class SessionFailText
{
    public static string Describe(int reason) => reason switch
    {
        (int)SessionFail.HostKeyChanged =>
            "主机身份密钥已变更，已拒绝连接；主机若已重装，请清除已信任主机指纹后重试",
        (int)SessionFail.VersionMismatch => "协议版本不匹配，请同时升级两端",
        (int)SessionFail.BadSignature => "主机签名校验失败",
        (int)SessionFail.Socket => "无法打开网络套接字",
        (int)SessionFail.Auth => "密码错误或主机拒绝了连接",
        (int)SessionFail.HostKeyRejected => "已拒绝主机指纹，未建立连接",
        _ => "连接超时：主机无响应",
    };
}
