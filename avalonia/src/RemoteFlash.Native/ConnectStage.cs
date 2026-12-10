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
    HostUnavailable = 8,
    NoForwarder = 9,
}
