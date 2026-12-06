using System.Reflection;
using System.Runtime.InteropServices;

namespace RemoteFlash.Native;

// One P/Invoke surface for both native implementations:
//   Windows -> remoteflash_ffi.dll   (avalonia/native/win)
//   Android -> libremoteflash_ffi.so (avalonia/native/android/rf_ffi.cpp)
// The resolver tries the platform names in order so the shared assembly does
// not need a per-platform compile.
internal static class NativeMethods
{
    private const string Library = "remoteflash";

    static NativeMethods()
    {
        NativeLibrary.SetDllImportResolver(typeof(NativeMethods).Assembly, Resolve);
    }

    private static IntPtr Resolve(string name, Assembly assembly, DllImportSearchPath? searchPath)
    {
        if (name != Library)
            return IntPtr.Zero;
        foreach (var candidate in new[] { "remoteflash_ffi", "libremoteflash_ffi.so" })
        {
            if (NativeLibrary.TryLoad(candidate, assembly, searchPath, out var handle))
                return handle;
            if (NativeLibrary.TryLoad(candidate, out handle))
                return handle;
        }
        return IntPtr.Zero;
    }

    [DllImport(Library)]
    internal static extern IntPtr rf_create();

    [DllImport(Library)]
    internal static extern void rf_destroy(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_set_state_dir(IntPtr handle, [MarshalAs(UnmanagedType.LPUTF8Str)] string dir);

    [DllImport(Library)]
    internal static extern int rf_start(
        IntPtr handle,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? host,
        int port,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? password,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? relay,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? relayKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? id,
        [In] byte[]? accountTicket,
        int accountTicketLength,
        int forceRelay,
        int codecCaps);

    [DllImport(Library)]
    internal static extern void rf_set_account_ticket(IntPtr handle, [In] byte[] accountTicket, int length);

    [DllImport(Library)]
    internal static extern void rf_stop(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_set_video_window(IntPtr handle, IntPtr hwnd);

    [DllImport(Library)]
    internal static extern void rf_set_android_surface(IntPtr handle, IntPtr jniEnv, IntPtr surface);

    [DllImport(Library)]
    internal static extern void rf_mouse_move(IntPtr handle, double x, double y);

    [DllImport(Library)]
    internal static extern void rf_mouse_button(IntPtr handle, int button, int down, double x, double y);

    [DllImport(Library)]
    internal static extern void rf_wheel(IntPtr handle, int dx, int dy, double x, double y);

    [DllImport(Library)]
    internal static extern void rf_key_hid(IntPtr handle, int page, int usage, int down);

    [DllImport(Library)]
    internal static extern void rf_key(IntPtr handle, int scan, int down);

    [DllImport(Library)]
    internal static extern void rf_release_all(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_set_keyboard_capture(IntPtr handle, int enabled);

    [DllImport(Library)]
    internal static extern void rf_post_text(IntPtr handle, [MarshalAs(UnmanagedType.LPUTF8Str)] string text);

    [DllImport(Library)]
    internal static extern void rf_set_config(IntPtr handle, int bitrateMbps, int fps, int codec, int chroma);

    [DllImport(Library)]
    internal static extern int rf_fill_media_info(IntPtr handle, [Out] long[] info);

    [DllImport(Library)]
    internal static extern void rf_send_file(IntPtr handle, [MarshalAs(UnmanagedType.LPUTF8Str)] string path);

    [DllImport(Library)]
    internal static extern int rf_file_progress(IntPtr handle, [Out] long[] counters);

    [DllImport(Library)]
    internal static extern IntPtr rf_current_file_name(IntPtr handle);

    [DllImport(Library)]
    internal static extern int rf_post_clipboard(IntPtr handle, [MarshalAs(UnmanagedType.LPUTF8Str)] string text);

    [DllImport(Library)]
    internal static extern IntPtr rf_fetch_clipboard(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_free_string(IntPtr text);

    [DllImport(Library)]
    internal static extern int rf_fill_stats(IntPtr handle, [Out] long[] counters);

    [DllImport(Library)]
    internal static extern int rf_cursor(IntPtr handle, [Out] long[] counters);

    [DllImport(Library)]
    internal static extern int rf_state(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_request_key_frame(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_network_changed(IntPtr handle);

    [DllImport(Library)]
    internal static extern IntPtr rf_host_key_prompt(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_respond_host_key(IntPtr handle, int accept);
}
