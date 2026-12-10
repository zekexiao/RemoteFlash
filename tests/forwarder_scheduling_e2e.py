#!/usr/bin/env python3
"""One master, two forwarders: region/load-aware choice, drain toggle and /healthz."""

import time

from relay_test_support import (
    connect, frame, http_json, loopback, read_record, relay_fixture, relay_ports, start_forwarder, start_master,
)

MAGIC = b"TFR3"
REGISTER, REGISTER_ACK, LOOKUP, REPLY, BIND = 1, 2, 3, 4, 10
ID = b"123456789"
KEY = bytes(range(32))
SECRET = "scheduling-secret"


def wait(what, check, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(0.2)
    raise SystemExit("timed out waiting for " + what)


def main():
    master_port, fwd_sh, admin_port = relay_ports()
    _, fwd_bj, _ = relay_ports()
    admin = "http://" + loopback(admin_port)
    with relay_fixture("forwarder-scheduling") as (bin_dir, temp, stack):
        start_master(stack, bin_dir, temp, "--forwarder-secret", SECRET, "--regions", "sh=127.0.0.0/8",
                     port=master_port, admin_port=admin_port, stderr=None)
        start_forwarder(stack, bin_dir, port=fwd_sh, master_port=master_port, secret=SECRET,
                        extra=["--region", "sh"], stderr=None)
        start_forwarder(stack, bin_dir, port=fwd_bj, master_port=master_port, secret=SECRET,
                        extra=["--region", "bj"], stderr=None)

        def status():
            return http_json(admin + "/api/status")[1]

        def nodes(kind="Tcp"):
            return {f["endpoint"]: f for f in status()["forwarders" + kind]}

        sh, bj = loopback(fwd_sh), loopback(fwd_bj)
        for kind in ("Udp", "Tcp"):
            seen = wait(kind + " forwarders", lambda: n if len(n := nodes(kind)) == 2 else None)
            assert seen[sh]["region"] == "sh" and seen[bj]["region"] == "bj", seen
            assert all(f["healthy"] and f["loadReported"] and not f["draining"] for f in seen.values()), seen
        print("both forwarders report region and load over udp and tcp")

        host = stack.enter_context(connect(master_port))
        host.sendall(frame(MAGIC + bytes([REGISTER]) + ID + KEY))
        ack = read_record(host)
        assert ack[4] == REGISTER_ACK and ack[5] == 0, ack.hex()

        def lookup():
            with connect(master_port) as client:
                client.sendall(frame(MAGIC + bytes([LOOKUP]) + ID))
                reply = read_record(client)
            assert reply[4] == REPLY and reply[5] == 0, reply.hex()
            read_record(host)  # PairOffer
            ip, port = reply[-38:-34], reply[-34:-32]
            return reply[6:54], f"{'.'.join(map(str, ip))}:{int.from_bytes(port, 'big')}"

        picks = [lookup()[1] for _ in range(4)]
        assert picks == [sh] * 4, picks
        print("lookups prefer the forwarder in the host and client region")

        def drain(endpoint, draining):
            code, body = http_json(admin + "/api/forwarders/drain", "POST",
                                   {"endpoint": endpoint, "draining": draining})
            assert code == 200 and body == {"ok": True}, (code, body)

        drain(sh, True)
        assert nodes()[sh]["draining"] and nodes("Udp")[sh]["draining"]
        assert status()["drainingForwarders"] == [sh]
        token, endpoint = lookup()
        assert endpoint == bj, endpoint
        print("draining moves new pairings to the other forwarder")

        # A pairing on the bj forwarder shows up as reported load.
        a = stack.enter_context(connect(fwd_bj))
        b = stack.enter_context(connect(fwd_bj))
        for side in (a, b):
            side.sendall(frame(MAGIC + bytes([BIND]) + token))
        a.sendall(frame(b"\x01ping"))
        assert read_record(b) == b"\x01ping"
        wait("pairing load", lambda: nodes()[bj]["load"] == 1)
        a.close()
        b.close()
        # Only the forwarder's next hello can bring the load back to zero.
        wait("reported load", lambda: nodes()[bj]["load"] == 0)
        print("forwarder load follows its reported pairings")

        drain(bj, True)
        with connect(master_port) as client:
            client.sendall(frame(MAGIC + bytes([LOOKUP]) + ID))
            reply = read_record(client)
        assert reply[4] == REPLY and reply[5] != 0, reply.hex()
        print("no pairing while every forwarder drains")
        drain(sh, False)
        drain(bj, False)
        assert lookup()[1] == sh
        code, _ = http_json(admin + "/api/forwarders/drain", "POST", {"endpoint": "nope", "draining": True},
                            accept_error=True)
        assert code == 400, code

        code, health = http_json(admin + "/healthz", accept_error=True)
        assert code == 200 and health["ok"], (code, health)
        assert {c["name"]: c["ok"] for c in health["checks"]} == {
            "database": True, "udp": True, "tcp": True, "sweeper": True}, health
        print("healthz reports database and discovery loops")
        print("FORWARDER SCHEDULING E2E PASS")


if __name__ == "__main__":
    main()
