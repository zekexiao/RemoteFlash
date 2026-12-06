#!/usr/bin/env python3
"""Built-in account control plane + relay integration test.

Starts remoteflash_master with --account-dir and remoteflash_forwarder on
non-default ports, enrolls a device through the account HTTP API, obtains a
signed ticket, and verifies that the master accepts the certificate/ticket,
rejects anonymous registrations and that the forwarder enforces the token HMAC.
"""

import base64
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

from relay_test_identity import HostIdentity

MAGIC = b"TFR3"
REGISTER, REGISTER_ACK, LOOKUP, REPLY, PAIROFFER, BIND = 1, 2, 3, 4, 9, 10
ID = b"123456789"
UNRELATED = b"987654321"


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


def account_auth(payload: bytes) -> bytes:
    return bytes([2]) + struct.pack("<Q", 0) + struct.pack("<H", len(payload)) + payload


def post(url: str, body: dict, token: str = "", admin: str = "") -> dict:
    request = urllib.request.Request(url, data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
    if token:
        request.add_header("Authorization", "Bearer " + token)
    if admin:
        request.add_header("X-Admin-Key", admin)
    with urllib.request.urlopen(request, timeout=10) as response:
        return json.load(response)


def get(url: str, token: str = "", admin: str = "") -> dict:
    request = urllib.request.Request(url)
    if token:
        request.add_header("Authorization", "Bearer " + token)
    if admin:
        request.add_header("X-Admin-Key", admin)
    with urllib.request.urlopen(request, timeout=10) as response:
        return json.load(response)


def delete(url: str, token: str = "") -> dict:
    request = urllib.request.Request(url, method="DELETE")
    if token:
        request.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(request, timeout=10) as response:
        return json.load(response)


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
    temp = tempfile.mkdtemp(prefix="rf-account-")
    master_port = 47930
    forwarder_port = 47931
    account_port = 18082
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
                "--account-dir",
                os.path.join(temp, "account"),
                "--token-secret",
                "relay-token-secret",
                "--state-file",
                os.path.join(temp, "master.state"),
                "--admin-addr",
                f"127.0.0.1:{account_port}",
                "--admin-key",
                "test-admin",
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
                "relay-token-secret",
                "--advertise-ip",
                "127.0.0.1",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        procs.append(forwarder)
        wait_port(master_port)
        wait_port(account_port)
        time.sleep(1.0)

        base = f"http://127.0.0.1:{account_port}"
        meta = get(base + "/v1/meta")
        assert meta["account"] is True, meta
        assert meta["account_auth"] is True, meta
        assert meta["access_key"] is False, meta
        assert meta["ticket_ttl"] > 0 and meta["enrollment_ttl"] > 0, meta
        signup = post(
            base + "/v1/signup",
            {"email": "e2e@example.com", "password": "password123"},
        )
        token = signup["token"]
        enrollment = post(base + "/v1/enrollments", {"name": "e2e host"}, token)
        identity = HostIdentity(bin_dir)
        host_key = identity.public
        claim = post(
            base + "/v1/claim",
            {
                "code": enrollment["code"],
                "host_key": base64.b64encode(host_key).decode(),
                "device_id": ID.decode(),
            },
            token,
        )
        cert = base64.b64decode(claim["cert"])
        assert len(cert) == 140, len(cert)
        assert claim["device_id"] == ID.decode()

        # Owner deletion removes the device record, frees the plan slot and
        # writes a revocation cutoff. Claim a temporary device first so the
        # main id used by the relay checks below is untouched.
        temp_enrollment = post(base + "/v1/enrollments", {"name": "temp host"}, token)
        temp_claim = post(
            base + "/v1/claim",
            {
                "code": temp_enrollment["code"],
                "host_key": base64.b64encode(host_key).decode(),
                "device_id": "223456789",
            },
            token,
        )
        assert temp_claim["device_id"] == "223456789"
        temp_base = MAGIC + bytes([REGISTER]) + b"223456789" + host_key
        with socket.create_connection(("127.0.0.1", master_port), timeout=5) as temp_host:
            temp_host.sendall(frame(identity.registration(temp_base, base64.b64decode(temp_claim["cert"]))))
            assert read_record(temp_host)[5] == 0
        assert get(base + "/api/status", admin="test-admin")["bindings"] == 1
        delete(base + "/v1/devices/223456789", token)
        # Deleting the account device also drops the relay binding, so the id
        # stops resolving instead of pointing at a revoked certificate.
        assert get(base + "/api/status", admin="test-admin")["bindings"] == 0
        remaining = get(base + "/v1/devices", token)["devices"]
        assert [d["device_id"] for d in remaining] == [ID.decode()], remaining
        try:
            post(base + "/v1/devices/223456789/ticket", {}, token)
            raise AssertionError("deleted device still issued a ticket")
        except urllib.error.HTTPError as error:
            assert error.code == 404, error.code
        # The freed slot can be used again (free allows two devices).
        third_enrollment = post(base + "/v1/enrollments", {"name": "third host"}, token)
        post(
            base + "/v1/claim",
            {
                "code": third_enrollment["code"],
                "host_key": base64.b64encode(host_key).decode(),
                "device_id": "323456789",
            },
            token,
        )
        assert len(get(base + "/v1/devices", token)["devices"]) == 2

        # Anonymous registration is refused with Unauthorized.
        host = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        host.sendall(frame(MAGIC + bytes([REGISTER]) + ID + host_key))
        ack = read_record(host)
        assert ack[:5] == MAGIC + bytes([REGISTER_ACK]) and ack[5] == 4, ack.hex()
        host.close()

        # A certificate without proof of possession cannot register.
        base_register = MAGIC + bytes([REGISTER]) + ID + host_key
        with socket.create_connection(("127.0.0.1", master_port), timeout=5) as unsigned:
            unsigned.sendall(frame(base_register + account_auth(cert)))
            assert read_record(unsigned)[5] == 4

        # The signed registration binds the id to the host key and is single-use.
        host = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        registration = identity.registration(base_register, cert)
        host.sendall(frame(registration))
        ack = read_record(host)
        assert ack[:5] == MAGIC + bytes([REGISTER_ACK]) and ack[5] == 0, ack.hex()
        with socket.create_connection(("127.0.0.1", master_port), timeout=5) as duplicate:
            duplicate.sendall(frame(registration))
            duplicate.settimeout(0.3)
            try:
                assert not duplicate.recv(1), "duplicate registration received a response"
            except socket.timeout:
                pass

        # A second host key cannot reuse the certificate (it is bound to the key).
        bad_key = bytearray(host_key)
        bad_key[0] ^= 1
        other = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        other.sendall(frame(identity.registration(MAGIC + bytes([REGISTER]) + UNRELATED + bytes(bad_key), cert)))
        bad_ack = read_record(other)
        assert bad_ack[5] == 4, bad_ack.hex()
        other.close()

        ticket = base64.b64decode(post(base + "/v1/devices/" + ID.decode() + "/ticket", {}, token)["ticket"])
        assert len(ticket) == 144, len(ticket)

        deadline = time.time() + 8
        while True:
            client = socket.create_connection(("127.0.0.1", master_port), timeout=5)
            client.sendall(frame(MAGIC + bytes([LOOKUP]) + ID + account_auth(ticket)))
            reply = read_record(client)
            if reply[:5] == MAGIC + bytes([REPLY]) and reply[5] == 0:
                break
            client.close()
            if time.time() >= deadline:
                raise AssertionError(reply.hex())
            time.sleep(0.2)
        assert len(reply) == 92, len(reply)
        relay_token = reply[6:22]
        token_mac = reply[22:54]
        offer = read_record(host)
        assert offer[4] == PAIROFFER and offer[5:21] == relay_token and offer[21:53] == token_mac, offer.hex()
        assert len(offer) == 59, len(offer)

        # Disabling the account revokes tickets issued before the change, so a
        # signed ticket can no longer be replayed for a new lookup.
        post(base + "/v1/admin/users/" + claim["user_id"] + "/status",
             {"status": "disabled"}, admin="test-admin")
        probe = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        probe.sendall(frame(MAGIC + bytes([LOOKUP]) + ID + account_auth(ticket)))
        revoked = read_record(probe)
        assert revoked[:5] == MAGIC + bytes([REPLY]) and revoked[5] == 4, revoked.hex()
        probe.close()

        # Forwarder rejects a Bind without the master's token MAC.
        bad_bind = socket.create_connection(("127.0.0.1", forwarder_port), timeout=5)
        bad_bind.sendall(frame(MAGIC + bytes([BIND]) + relay_token))
        try:
            assert bad_bind.recv(1) == b"", "forwarder accepted an unauthenticated bind"
        except socket.timeout:
            raise SystemExit("forwarder did not close an unauthenticated bind")
        bad_bind.close()

        # Two authenticated binds are paired and forward opaque records.
        f1 = socket.create_connection(("127.0.0.1", forwarder_port), timeout=5)
        f1.sendall(frame(MAGIC + bytes([BIND]) + relay_token + token_mac))
        f2 = socket.create_connection(("127.0.0.1", forwarder_port), timeout=5)
        f2.sendall(frame(MAGIC + bytes([BIND]) + relay_token + token_mac))
        f1.sendall(frame(b"\x01hello-account-relay"))
        assert read_record(f2) == b"\x01hello-account-relay"
        f2.sendall(frame(b"\x02back"))
        assert read_record(f1) == b"\x02back"
        print("ACCOUNT RELAY E2E PASS")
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
