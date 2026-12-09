"""Verify enterprise listener separation and mandatory network admission."""

import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import urllib.error
import urllib.request
from urllib.parse import urlencode

from relay_standalone_e2e import ACK, LOOKUP, REGISTER, REPLY, authenticated
from relay_test_support import EXE, frame, http_json, loopback, read_record, relay_fixture, relay_ports, start_process, wait_port


def main():
    postgres = os.environ.get("REMOTEFLASH_TEST_POSTGRES")
    if not postgres:
        print("REMOTEFLASH_TEST_POSTGRES is not configured")
        return 77
    with relay_fixture("enterprise-admission") as (bin_dir, temp, stack):
        relay, public, admin = relay_ports()
        exe = Path(bin_dir) / "master" / ("remoteflash_master" + EXE)
        log = Path(temp) / "master.log"
        args = [str(exe), "--mode", "enterprise", "--deployment-id", "enterprise-admission-test",
                "--port", str(relay), "--public-addr", loopback(public), "--admin-addr", loopback(admin),
                "--account-dir", str(Path(temp) / "account"), "--forwarder-secret", "test-worker",
                "--admin-key", "test-admin"]
        env = {**os.environ, "REMOTEFLASH_POSTGRES": postgres}
        for extra, reason in ((["--access-key", "disallowed"], "does not accept access keys"),
                              (["--public-addr", loopback(admin)], "separate --public-addr")):
            rejected = subprocess.run(args + extra, env=env, capture_output=True, text=True, timeout=8)
            assert rejected.returncode == 2 and reason in rejected.stderr
        rejected = subprocess.run(args, env={**env, "REMOTEFLASH_POSTGRES": ""}, capture_output=True, text=True, timeout=8)
        assert rejected.returncode == 2 and "requires --account-dir, REMOTEFLASH_POSTGRES" in rejected.stderr
        master = start_process(stack, args, log=log, env=env)
        try:
            for port in (relay, public, admin):
                wait_port(port, master)
            customer = "http://" + loopback(public)
            private = "http://" + loopback(admin)
            status, meta = http_json(customer + "/v1/meta")
            assert status == 200 and meta["mode"] == "enterprise" and meta["account_required"]
            assert meta["deployment_id"] == "enterprise-admission-test" and len(meta["issuer_key"]) == 64
            assert not meta["open"] and not meta["access_key"]
            status, start = http_json(customer + "/v1/signin/start", "POST", {})
            assert status == 200 and start["url"].startswith("/v1/signin?state=")
            assert len(start["poll"]) == 43 and len(start["confirmation"]) == 12
            assert http_json(customer + "/v1/signin", accept_error=True)[0] == 401
            for path in ("/", "/api/status", "/api/audit", "/v1/admin/stats"):
                assert http_json(customer + path, accept_error=True)[0] == 404
            assert http_json(customer + "/v1/signup", "POST", {}, accept_error=True)[0] == 404
            for path in ("/v1/login", "/v1/oidc/start", "/v1/oidc/poll"):
                assert http_json(customer + path, "POST", {}, accept_error=True)[0] == 404
            assert http_json(customer + "/v1/devices", accept_error=True)[0] == 401
            assert http_json(customer + "/v1/enrollments", "POST", {}, accept_error=True)[0] == 401
            assert http_json(private + "/v1/devices", accept_error=True)[0] == 404
            assert http_json(private + "/api/audit", accept_error=True)[0] == 401
            admin_headers = {"X-Admin-Key": "test-admin"}
            assert http_json(private + "/api/audit", headers=admin_headers)[0] == 200
            status, console = http_json(private + "/api/status", headers=admin_headers)
            assert status == 200 and console["createUsers"] is True
            status, created = http_json(private + "/v1/admin/users", "POST",
                                        {"email": "first@example.com", "password": "correct-password", "role": "member"},
                                        admin_headers)
            assert status == 201, created
            assert created["user"]["email"] == "first@example.com" and created["role"] == "admin" and len(created["org"]) == 32
            assert http_json(private + "/v1/admin/users", "POST",
                             {"email": "first@example.com", "password": "correct-password"}, admin_headers,
                             accept_error=True)[0] == 409

            def form(path, fields):
                data = urlencode(fields).encode()
                request = urllib.request.Request(customer + path, data=data,
                                                 headers={"Content-Type": "application/x-www-form-urlencoded"})
                try:
                    with urllib.request.urlopen(request, timeout=5) as response:
                        return response.status, response.headers.get_content_type(), response.read().decode()
                except urllib.error.HTTPError as error:
                    with error:
                        return error.code, error.headers.get_content_type(), error.read().decode()

            status, start = http_json(customer + "/v1/signin/start", "POST", {})
            assert status == 200
            state = start["url"].split("state=", 1)[1]
            with urllib.request.urlopen(customer + start["url"], timeout=5) as response:
                page = response.read().decode()
                assert response.status == 200 and response.headers.get_content_type() == "text/html"
            assert f'name="state" value="{state}"' in page
            body = json.dumps({"poll": start["poll"]}).encode()
            pending = urllib.request.Request(customer + "/v1/signin/poll", data=body,
                                             headers={"Content-Type": "application/json"})
            with urllib.request.urlopen(pending, timeout=5) as response:
                assert response.status == 204
            fields = {"state": state, "email": "first@example.com", "confirmation": start["confirmation"]}
            status, kind, page = form("/v1/signin", {**fields, "password": "wrong-password"})
            assert status == 200 and kind == "text/html" and 'name="password"' in page
            status, kind, page = form("/v1/signin", {**fields, "password": "correct-password"})
            assert status == 200 and "Sign-in verified" in page
            status, session = http_json(customer + "/v1/signin/poll", "POST", {"poll": start["poll"]})
            assert status == 200 and session["user"]["email"] == "first@example.com"
            status, me = http_json(customer + "/v1/me", headers={"Authorization": "Bearer " + session["token"]})
            assert status == 200 and me["user"]["email"] == "first@example.com"
            for request, reject in ((REGISTER, ACK), (LOOKUP, REPLY)):
                for message in (request, authenticated(request)):
                    with socket.socket(type=socket.SOCK_DGRAM) as udp, \
                         socket.create_connection(("127.0.0.1", relay), timeout=3) as tcp:
                        udp.settimeout(3)
                        udp.sendto(message, ("127.0.0.1", relay))
                        assert udp.recv(256) == reject + b"\x04"
                        tcp.sendall(frame(message))
                        assert read_record(tcp) == reject + b"\x04"
        except BaseException:
            print(log.read_text(), file=sys.stderr)
            raise
    print("Enterprise rejects open and access-key TCP/UDP admission; public and admin routes are disjoint")
    return 0


if __name__ == "__main__":
    sys.exit(main())
