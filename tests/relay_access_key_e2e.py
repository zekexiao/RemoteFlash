#!/usr/bin/env python3
"""Self-hosted access-key relay test: HMAC trailers, id binding, token MAC."""

import hashlib
import hmac
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request

MAGIC = b"TFR3"
REGISTER, REGISTER_ACK, LOOKUP, REPLY, PAIROFFER, BIND = 1, 2, 3, 4, 9, 10
ID = b"123456789"
SECRET = b"access-secret-" + b"x" * 80
TOKEN_SECRET = b"token-secret"


def frame(record: bytes) -> bytes:
    return struct.pack("<H", len(record)) + record


def read_record(sock: socket.socket) -> bytes:
    header = b""
    while len(header) < 2:
        chunk = sock.recv(2 - len(header))
        if not chunk:
            raise EOFError("eof in header")
        header += chunk
    (size,) = struct.unpack("<H", header)
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError("eof in body")
        data += chunk
    return data


def auth(base: bytes) -> bytes:
    nonce = os.urandom(16)
    header = bytes([1]) + struct.pack("<Q", int(time.time())) + struct.pack("<H", len(nonce)) + nonce
    key = hashlib.sha256(SECRET).digest()
    return header + hmac.new(key, base + header, hashlib.sha256).digest()


def wait_port(port: int, timeout: float = 10.0) -> None:
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                return
        except OSError:
            time.sleep(0.1)
    raise SystemExit(f"port {port} did not open")


def main() -> int:
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    bin_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "build", "win-release", "bin")
    exe = ".exe" if os.name == "nt" else ""
    temp = tempfile.mkdtemp(prefix="rf-access-")
    master_port = 47940
    forwarder_port = 47941
    admin_port = 18083
    procs = []
    try:
        master_exe = os.path.join(bin_dir, "master", "remoteflash_master" + exe)
        if not os.path.exists(master_exe):
            master_exe = os.path.join(bin_dir, "remoteflash_master" + exe)
        master = subprocess.Popen(
            [
                master_exe,
                "--port",
                str(master_port),
                "--access-key",
                SECRET.decode(),
                "--token-secret",
                TOKEN_SECRET.decode(),
                "--state-file",
                os.path.join(temp, "master.state"),
                "--admin-addr",
                f"127.0.0.1:{admin_port}",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        procs.append(master)
        forwarder = subprocess.Popen(
            [
                os.path.join(bin_dir, "remoteflash_forwarder" + exe),
                "--port",
                str(forwarder_port),
                "--master",
                f"127.0.0.1:{master_port}",
                "--master-secret",
                TOKEN_SECRET.decode(),
                "--advertise-ip",
                "127.0.0.1",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        procs.append(forwarder)
        wait_port(master_port)
        wait_port(admin_port)
        time.sleep(1.0)

        # /v1/meta reports the deployment capability without authentication.
        with urllib.request.urlopen(f"http://127.0.0.1:{admin_port}/v1/meta", timeout=10) as response:
            meta = json.load(response)
        assert meta["account"] is False, meta
        assert meta["account_auth"] is False, meta
        assert meta["access_key"] is True, meta

        host_key = os.urandom(32)
        base = MAGIC + bytes([REGISTER]) + ID + host_key

        anonymous = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        anonymous.sendall(frame(base))
        assert read_record(anonymous)[5] == 4, "anonymous register accepted"
        anonymous.close()

        host = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        registration = base + auth(base)
        host.sendall(frame(registration))
        ack = read_record(host)
        assert ack[:5] == MAGIC + bytes([REGISTER_ACK]) and ack[5] == 0, ack.hex()
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as duplicate:
            duplicate.settimeout(0.3)
            duplicate.sendto(registration, ("127.0.0.1", master_port))
            try:
                duplicate.recv(1024)
            except socket.timeout:
                pass
            else:
                raise AssertionError("master responded to a replay across transports")

        # The id is now bound to host_key: another key is rejected.
        other_key = bytearray(host_key)
        other_key[0] ^= 1
        other_base = MAGIC + bytes([REGISTER]) + ID + bytes(other_key)
        other = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        other.sendall(frame(other_base + auth(other_base)))
        assert read_record(other)[5] == 5, "id binding did not reject a different key"
        other.close()

        lookup_base = MAGIC + bytes([LOOKUP]) + ID
        anonymous = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        anonymous.sendall(frame(lookup_base))
        assert read_record(anonymous)[5] == 4, "anonymous lookup accepted"
        anonymous.close()

        deadline = time.time() + 8
        while True:
            client = socket.create_connection(("127.0.0.1", master_port), timeout=5)
            client.sendall(frame(lookup_base + auth(lookup_base)))
            reply = read_record(client)
            if reply[:5] == MAGIC + bytes([REPLY]) and reply[5] == 0:
                break
            client.close()
            if time.time() >= deadline:
                raise AssertionError(reply.hex())
            time.sleep(0.2)
        assert len(reply) == 92, len(reply)
        token = reply[6:22]
        token_mac = reply[22:54]
        offer = read_record(host)
        assert len(offer) == 59 and offer[5:21] == token and offer[21:53] == token_mac, offer.hex()

        bad = socket.create_connection(("127.0.0.1", forwarder_port), timeout=5)
        bad.sendall(frame(MAGIC + bytes([BIND]) + token))
        try:
            assert bad.recv(1) == b"", "forwarder accepted a bind without a mac"
        except socket.timeout:
            raise SystemExit("forwarder did not close an unauthenticated bind")
        bad.close()

        f1 = socket.create_connection(("127.0.0.1", forwarder_port), timeout=5)
        f1.sendall(frame(MAGIC + bytes([BIND]) + token + token_mac))
        f2 = socket.create_connection(("127.0.0.1", forwarder_port), timeout=5)
        f2.sendall(frame(MAGIC + bytes([BIND]) + token + token_mac))
        f1.sendall(frame(b"\x01hello-access-key-relay"))
        assert read_record(f2) == b"\x01hello-access-key-relay"
        f2.sendall(frame(b"\x02back"))
        assert read_record(f1) == b"\x02back"
        print("ACCESS KEY RELAY E2E PASS")
        return 0
    finally:
        for process in reversed(procs):
            process.terminate()
        for process in reversed(procs):
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
        shutil.rmtree(temp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
