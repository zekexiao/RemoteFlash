namespace RemoteFlash.Native;

// Normalized remote pointer over the video picture. The shape vocabulary
// matches remoteflash::CursorShape in core/include/remoteflash/protocol.h.
public readonly record struct CursorSnapshot(double X, double Y, bool Visible, int Shape);
