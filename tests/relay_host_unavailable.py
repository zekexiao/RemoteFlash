"""Check the initial device-ID stage against a real relay master."""

import ctypes
import os
import socket
import sys
import time
from contextlib import contextmanager

from relay_test_support import loopback, relay_fixture, relay_ports, start_master


DEVICE_ID = b"123456789"
HOST_UNAVAILABLE = 8
RENDEZVOUS = 2

ffi = ctypes.CDLL(sys.argv[2])
ffi.rf_create.restype = ctypes.c_void_p
ffi.rf_start.argtypes = [
    ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_char_p,
    ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
    ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_void_p,
]
ffi.rf_connect_stage.argtypes = [ctypes.c_void_p]
ffi.rf_destroy.argtypes = [ctypes.c_void_p]
ffi.rf_destroy.restype = None


@contextmanager
def session(port, tcp_only=False):
    handle = ffi.rf_create()
    assert handle
    try:
        assert ffi.rf_start(handle, b"", 47800, b"test-only", loopback(port).encode(), b"",
                            DEVICE_ID, None, 0, 0, 0, tcp_only, None, 0, 0, None)
        yield handle
    finally:
        ffi.rf_destroy(handle)


def wait_for_stage(handle, expected):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        stage = ffi.rf_connect_stage(handle)
        if stage == expected:
            return
        time.sleep(0.02)
    raise AssertionError(f"Expected stage {expected}, got {stage}")


def main():
    os.environ.pop("REMOTEFLASH_TCP_ONLY", None)
    with relay_fixture("relay-host-unavailable") as (bin_dir, temp, stack):
        port, _ = relay_ports(with_forwarder=False)
        start_master(stack, bin_dir, temp, port=port)

        for tcp_only in (False, True):
            with session(port, tcp_only) as handle:
                wait_for_stage(handle, HOST_UNAVAILABLE)

        # TCP still reports NotFound, but the device is registered over UDP.
        # Without a forwarder the UDP response is NoForwarder, not NotFound.
        with socket.socket(type=socket.SOCK_DGRAM) as host:
            host.settimeout(2)
            host.sendto(b"TFR3\x01" + DEVICE_ID + bytes(range(32)), ("127.0.0.1", port))
            assert host.recv(256) == b"TFR3\x02\x00"
            with session(port) as handle:
                wait_for_stage(handle, RENDEZVOUS)
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    assert ffi.rf_connect_stage(handle) == RENDEZVOUS
                    time.sleep(0.02)


if __name__ == "__main__":
    main()
