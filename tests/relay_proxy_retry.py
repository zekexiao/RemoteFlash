"""An ongoing device-ID session must use the current proxy on each lookup."""

import ctypes
import socket
import sys


def listen():
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    sock.listen()
    sock.settimeout(6)
    return sock


def expect_lookup(listener):
    connection, _ = listener.accept()
    with connection:
        connection.settimeout(2)
        with connection.makefile("rb") as stream:
            assert stream.readline() == b"CONNECT master.invalid:47810 HTTP/1.1\r\n"


ffi = ctypes.CDLL(sys.argv[1])
resolver = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int)
)
ffi.rf_create.restype = ctypes.c_void_p
ffi.rf_start.argtypes = [
    ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_char_p,
    ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
    ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, resolver,
]
ffi.rf_destroy.argtypes = [ctypes.c_void_p]

with listen() as first_proxy, listen() as second_proxy:
    first_port = first_proxy.getsockname()[1]
    second_port = second_proxy.getsockname()[1]
    current_port = first_port
    resolved = []

    @resolver
    def resolve(destination, host, size, port):
        resolved.append(destination)
        ctypes.memmove(host, b"127.0.0.1\0", 10)
        port[0] = current_port
        return 1

    handle = ffi.rf_create()
    assert handle
    try:
        assert ffi.rf_start(handle, b"", 47800, b"test-only", b"master.invalid", b"", b"123456789",
                            None, 0, 0, 0, 1, b"127.0.0.1", first_port, 0, resolve)
        expect_lookup(first_proxy)
        current_port = second_port
        try:
            expect_lookup(second_proxy)
        except TimeoutError as ex:
            raise AssertionError(f"No master lookup through the new proxy; resolver saw {resolved}") from ex
        assert resolved[:2] == [b"master.invalid:47810"] * 2, resolved
    finally:
        ffi.rf_destroy(handle)
