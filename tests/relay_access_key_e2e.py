#!/usr/bin/env python3
"""Self-hosted access-key relay test: HMAC trailers, id binding, token MAC."""

import hashlib
import hmac
import os
import socket
import struct
import time

from relay_test_support import (
    frame, http_json, loopback, read_record, relay_fixture, relay_ports, start_forwarder, start_master,
)

MAGIC = b"TFR3"
REGISTER, REGISTER_ACK, LOOKUP, REPLY, PAIROFFER, BIND = 1, 2, 3, 4, 9, 10
ID = b"123456789"
SECRET = b"access-secret-" + b"x" * 80
TOKEN_SECRET = b"token-secret"


def auth(base: bytes) -> bytes:
    nonce = os.urandom(16)
    header = bytes([1]) + struct.pack("<Q", int(time.time())) + struct.pack("<H", len(nonce)) + nonce
    key = hashlib.sha256(SECRET).digest()
    return header + hmac.new(key, base + header, hashlib.sha256).digest()


def main() -> int:
    with relay_fixture("access") as (bin_dir, temp, stack):
        master_port, forwarder_port, admin_port = relay_ports()
        start_master(stack, bin_dir, temp, "--access-key", SECRET.decode(), "--token-secret", TOKEN_SECRET.decode(),
                     port=master_port, admin_port=admin_port)
        start_forwarder(stack, bin_dir, port=forwarder_port, master_port=master_port, secret=TOKEN_SECRET.decode())

        # /v1/meta reports the deployment capability without authentication.
        _, meta = http_json("http://" + loopback(admin_port) + "/v1/meta")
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

        deadline = time.monotonic() + 8
        while True:
            client = socket.create_connection(("127.0.0.1", master_port), timeout=5)
            client.sendall(frame(lookup_base + auth(lookup_base)))
            reply = read_record(client)
            if reply[:5] == MAGIC + bytes([REPLY]) and reply[5] == 0:
                break
            client.close()
            if time.monotonic() >= deadline:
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


if __name__ == "__main__":
    raise SystemExit(main())
