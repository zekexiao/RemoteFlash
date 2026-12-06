namespace RemoteFlash.Native;

// Mirrors remoteflash::ConnectStage in session/stream_client.h.
public enum ConnectStage
{
    Idle = 0,
    Resolving = 1,
    Rendezvous = 2,
    Probing = 3,
    Handshaking = 4,
    Activating = 5,
    Active = 6,
    Failed = 7,
}

public static class ConnectStageText
{
    // Short progress label shown while the session has not activated yet.
    public static string Describe(int stage) => stage switch
    {
        (int)ConnectStage.Resolving => "解析地址",
        (int)ConnectStage.Rendezvous => "查询中继",
        (int)ConnectStage.Probing => "连接主机",
        (int)ConnectStage.Handshaking => "握手认证",
        (int)ConnectStage.Activating => "激活会话",
        (int)ConnectStage.Active => "已连接",
        _ => "",
    };

    // Name the leg that stalled: an unreachable relay must not be reported as
    // "the host did not answer".
    public static string DescribeTimeout(int stage) => stage switch
    {
        (int)ConnectStage.Resolving => "连接超时：无法解析主机或中继地址",
        (int)ConnectStage.Rendezvous => "连接超时：中继没有回应，请检查中继地址和网络",
        (int)ConnectStage.Probing => "连接超时：主机没有响应，可能离线或 NAT 不通",
        (int)ConnectStage.Handshaking => "连接超时：主机未完成握手认证",
        (int)ConnectStage.Activating => "连接超时：主机未接受会话，可能已有会话或密码已轮换",
        _ => "连接超时：主机无响应",
    };
}
