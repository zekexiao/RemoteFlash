"""Shared TCP and process helpers for the relay end-to-end tests."""

import socket
import struct
import subprocess
import time

RECORD_SIZE = struct.Struct("<H")


def frame(record: bytes) -> bytes:
    return RECORD_SIZE.pack(len(record)) + record


def read_exact(sock: socket.socket, size: int) -> bytes:
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError(f"expected {size} bytes, got {len(data)}")
        data.extend(chunk)
    return bytes(data)


def read_record(sock: socket.socket) -> bytes:
    (size,) = RECORD_SIZE.unpack(read_exact(sock, RECORD_SIZE.size))
    return read_exact(sock, size)


def wait_port(port: int, process: subprocess.Popen, timeout: float = 10.0) -> None:
    deadline = time.monotonic() + timeout
    while (remaining := deadline - time.monotonic()) > 0:
        if (status := process.poll()) is not None:
            raise SystemExit(f"process exited with status {status} before port {port} opened")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=min(remaining, 0.5)):
                return
        except OSError:
            time.sleep(min(remaining, 0.05))
    raise SystemExit(f"port {port} did not open")


def stop_process(process: subprocess.Popen) -> None:
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
