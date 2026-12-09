using System.Runtime.InteropServices;

namespace RemoteFlash.Native;

// One P/Invoke surface for both native implementations:
//   Windows -> remoteflash_ffi.dll   (avalonia/native/win)
//   Linux   -> libremoteflash_ffi.so (avalonia/native/linux, X11)
//   Android -> libremoteflash_ffi.so (avalonia/native/android/rf_ffi.cpp)
// Each runtime expands the bare name the way its platform expects, so no
// DllImport resolver is needed.
internal static class NativeMethods
{
    private const string Library = "remoteflash_ffi";

    [DllImport(Library)]
    internal static extern IntPtr rf_create();

    [DllImport(Library)]
    internal static extern void rf_destroy(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_set_state_dir(IntPtr handle, [MarshalAs(UnmanagedType.LPUTF8Str)] string dir);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate int RelayProxyResolver(IntPtr destination, IntPtr proxyHost, int hostSize, out int proxyPort);

    [DllImport(Library)]
    internal static extern int rf_prepare_managed_controller(IntPtr handle, [Out] byte[] publicKey, int length);

    [DllImport(Library)]
    internal static extern int rf_start_v2(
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
        int codecCaps,
        int relayTcpOnly,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? proxyHost,
        int proxyPort,
        int proxySocks5,
        RelayProxyResolver? relayProxyResolver,
        int deploymentMode,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? deploymentId);

    [DllImport(Library)]
    internal static extern void rf_set_account_ticket(IntPtr handle, [In] byte[] accountTicket, int length);

    [DllImport(Library)]
    internal static extern void rf_stop(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_set_video_window(IntPtr handle, IntPtr hwnd);

    [DllImport(Library)]
    internal static extern nuint rf_x11_create_video_window(nuint parent);

    [DllImport(Library)]
    internal static extern void rf_x11_destroy_video_window(nuint window);

    [DllImport(Library)]
    internal static extern void rf_x11_activate_window(nuint window);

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
    internal static extern void rf_set_clipboard_sync_enabled(IntPtr handle, int enabled);

    [DllImport(Library)]
    internal static extern int rf_fill_media_info(IntPtr handle, [Out] long[] info);

    [DllImport(Library)]
    internal static extern IntPtr rf_session_details(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_send_file(IntPtr handle, [MarshalAs(UnmanagedType.LPUTF8Str)] string path);

    [DllImport(Library)]
    internal static extern int rf_file_progress(IntPtr handle, [Out] long[] counters);

    [DllImport(Library)]
    internal static extern int rf_file_fail_reason(IntPtr handle);

    [DllImport(Library)]
    internal static extern IntPtr rf_current_file_name(IntPtr handle);

    [DllImport(Library)]
    internal static extern int rf_post_clipboard(IntPtr handle, int mode, byte[] data, int size);

    [DllImport(Library)]
    internal static extern IntPtr rf_fetch_clipboard(IntPtr handle, out int mode, out int size, out ulong clock);

    [DllImport(Library)]
    internal static extern void rf_report_clipboard_result(IntPtr handle, ulong clock, int applied);

    [DllImport(Library)]
    internal static extern void rf_free_string(IntPtr text);

    [DllImport(Library)]
    internal static extern int rf_fill_stats(IntPtr handle, [Out] long[] counters);

    [DllImport(Library)]
    internal static extern int rf_cursor(IntPtr handle, [Out] long[] counters);

    [DllImport(Library)]
    internal static extern void rf_set_remote_cursor_visible(IntPtr handle, int visible);

    [DllImport(Library)]
    internal static extern int rf_state(IntPtr handle);

    [DllImport(Library)]
    internal static extern int rf_connect_stage(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_request_key_frame(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_network_changed(IntPtr handle);

    [DllImport(Library)]
    internal static extern IntPtr rf_host_key_prompt(IntPtr handle);

    [DllImport(Library)]
    internal static extern void rf_respond_host_key(IntPtr handle, int accept);
}
