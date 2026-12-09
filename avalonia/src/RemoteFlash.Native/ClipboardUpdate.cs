namespace RemoteFlash.Native;

public enum ClipboardMode { Text = 1, Clear = 2, Png = 3 }

public sealed record ClipboardUpdate(ClipboardMode Mode, byte[] Data, ulong Clock = 0);
