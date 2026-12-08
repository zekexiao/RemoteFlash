#!/usr/bin/env python3
"""Admin console API test: status, forget-id and the built-in account panel."""

import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

from relay_test_identity import HostIdentity
from relay_test_support import frame, read_record, stop_process, wait_port

MAGIC = b"TFR3"
REGISTER, REGISTER_ACK = 1, 2
ID_COLLISION = 2
ID = b"123456789"


def request(url: str, method: str = "GET", body=None, header=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(url, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    for key, value in (header or {}).items():
        req.add_header(key, value)
    try:
        with urllib.request.urlopen(req, timeout=10) as response:
            return response.status, json.load(response)
    except urllib.error.HTTPError as error:
        raw = error.read()
        try:
            return error.code, json.loads(raw or b"{}")
        except json.JSONDecodeError:
            return error.code, {}


def check_http_contract(admin, auth, user_id):
    def check(path, method, status, expected, body=None, headers=None):
        req = urllib.request.Request(admin + path, data=body, method=method, headers=headers or {})
        try:
            response = urllib.request.urlopen(req, timeout=10)
        except urllib.error.HTTPError as error:
            response = error
        with response:
            assert response.code == status, (method, path, response.code, status)
            assert response.headers["X-Content-Type-Options"] == "nosniff", path
            assert "Allow" not in response.headers, path
            raw = response.read()
            if isinstance(expected, dict):
                assert response.headers["Content-Type"] == "application/json; charset=utf-8", path
                assert response.headers["Cache-Control"] == "no-store", path
                assert json.loads(raw) == expected, (path, raw)
            else:
                assert raw == expected, (path, raw)
                if raw:
                    assert response.headers["Content-Type"] == "text/plain; charset=utf-8", path

    unsupported = {"error": "method_not_allowed", "message": "请求方法不支持"}
    bad_json = {"error": "bad_json", "message": "请求体不是 JSON"}
    bad_body = {"error": "bad_request", "message": "请求体过大或为空"}
    check("/api/audit", "POST", 401, b"unauthorized\n")
    check("/api/audit", "POST", 405, b"method not allowed\n", headers=auth)
    check("/api/forget-id", "POST", 400, bad_json, b"[]", auth)
    check("/api/forget-id", "POST", 400, bad_body, b" " * 4097, auth)
    check("/api/forget-id", "POST", 400, b"bad request\n", b'{"ID":"123456789","id":123456789}', auth)
    check("/api/forget-id", "POST", 404, b"id is not bound\n", b'{"id":"123456789"}', auth)
    check("/v1/admin/users", "POST", 405, unsupported)
    for path in ("/Healthz", "/healthz/", "/v1/Devices", "/v1/devices/", "/v1/devices/invalid/ticket",
                 "/v1/devices/123456789/Ticket", "/v1/devices/123456789/ticket/"):
        check(path, "GET", 404, b"")
    check("/v1/devices/123456789/ticket", "GET", 405, unsupported)
    check("/v1/devices/123456789", "POST", 404, b"")
    check("/v1/enrollments", "POST", 401, {"error": "unauthorized", "message": "请先登录"}, b"[]")
    for action in ("UNKNOWN", ""):
        path = f"/v1/admin/users/{user_id}/{action}"
        check(path, "POST", 403, {"error": "forbidden", "message": "管理员密钥无效"})
        check(path, "POST", 400, bad_json, b"[]", auth)
        check(path, "POST", 404, b"", b"{}", auth)


def main() -> int:
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    bin_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "build", "win-release", "bin")
    exe = ".exe" if os.name == "nt" else ""
    temp = tempfile.mkdtemp(prefix="rf-admin-")
    master_port = 47950
    admin_port = 18086
    procs = []
    master_exe = os.path.join(bin_dir, "master", "remoteflash_master" + exe)
    if not os.path.exists(master_exe):
        master_exe = os.path.join(bin_dir, "remoteflash_master" + exe)
    master_args = [
        master_exe,
        "--port",
        str(master_port),
        "--account-dir",
        os.path.join(temp, "account"),
        "--state-file",
        os.path.join(temp, "master.state"),
        "--admin-addr",
        f"127.0.0.1:{admin_port}",
        "--admin-key",
        "admin-test",
    ]
    try:
        master = subprocess.Popen(
            master_args,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        procs.append(master)
        wait_port(master_port, master)
        wait_port(admin_port, master)

        admin = f"http://127.0.0.1:{admin_port}"
        auth = {"Authorization": "Bearer admin-test"}
        with urllib.request.urlopen(admin + "/", timeout=10) as response:
            page = response.read().decode("utf-8")
            csp = response.headers.get("Content-Security-Policy", "")
        assert "remoteflash 控制台" in page and "/admin.js" in page and "/admin.css" in page
        assert "script-src 'self'" in csp and "unsafe-inline" not in csp, csp
        with urllib.request.urlopen(admin + "/admin.js", timeout=10) as response:
            assert response.status == 200
            assert "javascript" in response.headers.get("Content-Type", "")
        with urllib.request.urlopen(admin + "/admin.css", timeout=10) as response:
            assert response.status == 200
            assert "text/css" in response.headers.get("Content-Type", "")
        status, body = request(admin + "/api/status", header=auth)
        assert status == 200 and "uptimeSeconds" in body, (status, body)
        assert body["hostsUdp"] == [] and body["hostsTcp"] == [], body
        assert body["forwardersUdp"] == [] and body["forwardersTcp"] == [], body
        assert body["accountConfigured"] is True, body
        status, _ = request(admin + "/api/status")
        assert status == 401, status

        # Create an account and register a host with its device certificate.
        email = "admin-e2e@example.com"
        identity = HostIdentity(bin_dir)
        host_key = identity.public
        status, body = request(admin + "/v1/signup", "POST",
                               {"email": email, "password": "password123"})
        assert status == 201, (status, body)
        token = body["token"]
        status, body = request(admin + "/v1/enrollments", "POST", {"name": "pc"},
                               {"Authorization": "Bearer " + token})
        assert status == 201, (status, body)
        status, body = request(admin + "/v1/claim", "POST", {
            "code": body["code"], "host_key": base64.b64encode(host_key).decode(), "device_id": ID.decode()
        })
        assert status == 201, (status, body)
        user_id = body["user_id"]
        cert = base64.b64decode(body["cert"])
        assert len(cert) == 140, len(cert)
        check_http_contract(admin, auth, user_id)

        base = MAGIC + bytes([REGISTER]) + ID + host_key
        ack_header = MAGIC + bytes([REGISTER_ACK])
        with socket.create_connection(("127.0.0.1", master_port), timeout=5) as host:
            host.sendall(frame(identity.registration(base, cert)))
            ack = read_record(host)
            assert ack[:5] == ack_header and ack[5] == 0, ack.hex()
            status, body = request(admin + "/api/status", header=auth)
            assert status == 200 and body["bindings"] == 1, (status, body)
            status, _ = request(admin + "/api/forget-id", "POST", {"id": ID.decode()}, auth)
            assert status == 200, status
            status, body = request(admin + "/api/status", header=auth)
            assert status == 200 and body["bindings"] == 0, (status, body)

        # The same certificate re-establishes the binding on a new connection.
        # The master may still be removing the old TCP registration.
        deadline = time.monotonic() + 5
        with socket.create_connection(("127.0.0.1", master_port), timeout=5) as host:
            while True:
                host.sendall(frame(identity.registration(base, cert)))
                ack = read_record(host)
                assert ack[:5] == ack_header and len(ack) >= 6, ack.hex()
                if ack[5] == 0:
                    break
                assert ack[5] == ID_COLLISION and time.monotonic() < deadline, ack.hex()
                time.sleep(0.05)
            status, body = request(admin + "/api/status", header=auth)
            assert status == 200 and body["bindings"] == 1, (status, body)

        # Account admin endpoints are served by the master itself.
        status, body = request(admin + "/v1/admin/users", header=auth)
        assert status == 200 and any(u["email"] == email for u in body["users"]), (status, body)
        assert any(d["device_id"] == ID.decode() for d in body["devices"]), body
        status, _ = request(admin + f"/v1/admin/users/{user_id}/plan", "POST", {"plan": "pro"}, auth)
        assert status == 200, status
        status, body = request(admin + "/v1/admin/users", header=auth)
        assert next(u for u in body["users"] if u["id"] == user_id)["plan"] == "pro", body

        # Shares can be listed and revoked from the admin console.
        status, body = request(admin + "/v1/signup", "POST",
                               {"email": "grantee@example.com", "password": "password123"})
        assert status == 201, (status, body)
        grantee_id = body["user"]["id"]
        status, _ = request(admin + f"/v1/devices/{ID.decode()}/share", "POST",
                            {"email": "grantee@example.com", "permission": "view"},
                            {"Authorization": "Bearer " + token})
        assert status == 200, status
        status, body = request(admin + "/v1/admin/users", header=auth)
        share = next(s for s in body["shares"] if s["device_id"] == ID.decode())
        assert share["user_id"] == grantee_id and share["permission"] == "view", share
        assert share["email"] == "grantee@example.com", share
        status, _ = request(admin + f"/v1/admin/shares/{ID.decode()}/{grantee_id}", "DELETE", header=auth)
        assert status == 200, status
        status, body = request(admin + "/v1/admin/users", header=auth)
        assert not body["shares"], body

        # An admin password reset succeeds; the old session is revoked.
        status, _ = request(admin + f"/v1/admin/users/{user_id}/password", "POST",
                            {"password": "new-password-123"}, auth)
        assert status == 200, status
        status, _ = request(admin + "/v1/me", header={"Authorization": "Bearer " + token})
        assert status == 401, status

        # Wrong passwords are throttled by the master, not left to a proxy.
        for _ in range(5):
            status, _ = request(admin + "/v1/login", "POST",
                                {"email": email, "password": "wrong-password"})
        assert status == 429, status
        status, _ = request(admin + "/v1/login", "POST",
                            {"email": email, "password": "password123"})
        assert status == 429, status

        status, _ = request(admin + f"/v1/admin/users/{user_id}/status", "POST",
                            {"status": "disabled"}, auth)
        assert status == 200, status
        status, body = request(admin + "/v1/admin/users", header=auth)
        assert next(u for u in body["users"] if u["id"] == user_id)["status"] == "disabled", body
        status, _ = request(admin + f"/v1/admin/devices/{ID.decode()}", "DELETE", header=auth)
        assert status == 200, status
        status, body = request(admin + "/v1/admin/users", header=auth)
        assert not any(d["device_id"] == ID.decode() for d in body["devices"]), body

        # A deleted device's certificate is rejected even though its signature
        # still verifies: the master consults the account revocation cutoff.
        host = socket.create_connection(("127.0.0.1", master_port), timeout=5)
        host.sendall(frame(identity.registration(base, cert)))
        assert read_record(host)[5] == 4, "deleted device certificate accepted"
        host.close()

        # The audit trail records login blocks and admin mutations, and is
        # protected by the same admin key.
        status, body = request(admin + "/api/audit", header=auth)
        assert status == 200, status
        kinds = {event["kind"] for event in body["events"]}
        assert {"login_blocked", "admin"} <= kinds, kinds
        details = " ".join(event["detail"] for event in body["events"])
        assert f"plan {user_id}=pro" in details, details
        assert f"reset-password {user_id}" in details, details
        status, body = request(admin + "/api/audit?limit=1", header=auth)
        assert status == 200 and len(body["events"]) == 1, body
        status, _ = request(admin + "/api/audit")
        assert status == 401, status

        # Account rows and audit events live in SQLite and survive a restart.
        master.terminate()
        master.wait(timeout=10)
        procs.remove(master)
        master = subprocess.Popen(master_args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        procs.append(master)
        wait_port(master_port, master)
        wait_port(admin_port, master)
        status, body = request(admin + "/v1/admin/users", header=auth)
        assert status == 200, status
        user = next(u for u in body["users"] if u["id"] == user_id)
        assert user["plan"] == "pro" and user["status"] == "disabled", user
        status, body = request(admin + "/api/audit", header=auth)
        assert status == 200, status
        details = " ".join(event["detail"] for event in body["events"])
        assert f"plan {user_id}=pro" in details, details
        print("ADMIN E2E PASS")
        return 0
    finally:
        for process in reversed(procs):
            stop_process(process)
        shutil.rmtree(temp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
