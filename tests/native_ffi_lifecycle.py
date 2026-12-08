"""Exercise the desktop C ABI without a renderer or network connection."""

import ctypes
import sys


ffi = ctypes.CDLL(sys.argv[1])
handle_t = ctypes.c_void_p
stats_t = ctypes.c_int64 * 22


def bind(name, result, *args):
    fn = getattr(ffi, name)
    fn.restype = result
    fn.argtypes = args
    return fn


create = bind("rf_create", handle_t)
destroy = bind("rf_destroy", None, handle_t)
stop = bind("rf_stop", None, handle_t)
fill_stats = bind("rf_fill_stats", ctypes.c_int, handle_t, ctypes.POINTER(ctypes.c_int64))
get_stage = bind("rf_connect_stage", ctypes.c_int, handle_t)
set_video_window = bind("rf_set_video_window", None, handle_t, ctypes.c_void_p)
get_file_name = bind("rf_current_file_name", ctypes.c_void_p, handle_t)
free_string = bind("rf_free_string", None, ctypes.c_void_p)

assert hasattr(ffi, "rf_file_fail_reason") == (sys.platform != "darwin")

first, second = create(), create()
try:
    assert first and second and first != second
    stats = stats_t()
    assert fill_stats(None, stats) == 0
    assert fill_stats(first, None) == 0
    for handle in (first, second):
        assert fill_stats(handle, stats) == 1
        assert get_stage(handle) == 0

    name = get_file_name(first)
    assert name is not None
    try:
        assert ctypes.string_at(name) == b""
    finally:
        free_string(name)

    set_video_window(first, None)
    stop(first)
    assert fill_stats(first, stats) == 1
    destroy(first)
    assert get_file_name(first) is None
    assert fill_stats(first, stats) == 0
    assert fill_stats(second, stats) == 1
    stop(first)
finally:
    destroy(first)
    destroy(second)
