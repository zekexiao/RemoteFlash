"""Verify enterprise listener separation and mandatory network admission."""

import os
from pathlib import Path
import socket
import subprocess
import sys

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
            for path in ("/", "/api/status", "/api/audit", "/v1/admin/stats"):
                assert http_json(customer + path, accept_error=True)[0] == 404
            assert http_json(customer + "/v1/signup", "POST", {}, accept_error=True)[0] == 404
            assert http_json(customer + "/v1/devices", accept_error=True)[0] == 401
            assert http_json(customer + "/v1/enrollments", "POST", {}, accept_error=True)[0] == 401
            assert http_json(private + "/v1/devices", accept_error=True)[0] == 404
            assert http_json(private + "/api/audit", accept_error=True)[0] == 401
            assert http_json(private + "/api/audit", headers={"X-Admin-Key": "test-admin"})[0] == 200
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
