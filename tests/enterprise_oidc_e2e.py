"""Drive actual OIDC discovery, PKCE exchange, token verification and organization RBAC."""

import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from threading import Thread
from time import time
from urllib.parse import parse_qs, urlencode, urlsplit
from urllib.request import Request, urlopen

from relay_test_identity import HostIdentity
from relay_test_support import EXE, http_json, loopback, relay_fixture, relay_ports, start_process, wait_port


def encoded(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def serve_issuer(stack, folder):
    key = Path(folder) / "issuer.pem"
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-out", str(key),
                    "-pkeyopt", "rsa_keygen_bits:2048"], check=True, capture_output=True)
    modulus = subprocess.check_output(["openssl", "rsa", "-in", str(key), "-noout", "-modulus"])
    key_set = {"keys": [{"kty": "RSA", "kid": "local-test", "alg": "RS256", "use": "sig",
                         "n": encoded(bytes.fromhex(modulus.decode().strip().split("=")[1])), "e": "AQAB"}]}
    codes = {}

    class Issuer(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def reply(self, value, status=200):
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(json.dumps(value).encode())

        def do_GET(self):
            if self.path == "/.well-known/openid-configuration":
                self.reply({"issuer": origin, "authorization_endpoint": origin + "/authorize",
                            "token_endpoint": origin + "/token", "jwks_uri": origin + "/keys"})
            elif self.path == "/keys":
                self.reply(key_set)
            else:
                self.reply({}, 404)

        def do_POST(self):
            data = parse_qs(self.rfile.read(int(self.headers["Content-Length"])).decode())
            entry = codes.pop(data.get("code", [""])[0], None)
            if self.path != "/token" or entry is None:
                self.reply({}, 400)
                return
            params, subject, overrides = entry
            if (data["grant_type"] != ["authorization_code"] or data["client_id"] != params["client_id"] or
                data["redirect_uri"] != params["redirect_uri"] or params["code_challenge_method"] != ["S256"] or
                encoded(hashlib.sha256(data["code_verifier"][0].encode()).digest()) != params["code_challenge"][0]):
                self.reply({}, 400)
                return
            claims = {"iss": origin, "aud": "rf-client", "sub": subject, "iat": int(time()),
                      "exp": int(time()) + 60, "nonce": params["nonce"][0], **overrides}
            message = (encoded(b'{"alg":"RS256","kid":"local-test"}') + "." +
                       encoded(json.dumps(claims).encode())).encode()
            signature = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", str(key)], input=message)
            self.reply({"id_token": message.decode() + "." + encoded(signature)})

    server = ThreadingHTTPServer(("127.0.0.1", 47826), Issuer)
    origin = "http://" + loopback(server.server_port)
    stack.callback(server.server_close)
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    stack.callback(server.shutdown)
    return origin, codes


def browser_callback(redirect, params, code):
    with urlopen(redirect + "?" + urlencode({"state": params["state"][0], "code": code}), timeout=5) as response:
        return re.search(r'name="approval" value="([^"]+)"', response.read().decode())[1]


def main():
    postgres = os.environ.get("REMOTEFLASH_TEST_POSTGRES_OIDC")
    if not postgres or shutil.which("openssl") is None:
        print("Requires REMOTEFLASH_TEST_POSTGRES_OIDC and openssl")
        return 77
    with relay_fixture("enterprise-oidc") as (bin_dir, temp, stack):
        issuer, codes = serve_issuer(stack, temp)
        relay, public_port, admin_port = relay_ports()
        customer, private = "http://" + loopback(public_port), "http://" + loopback(admin_port)
        redirect = customer + "/v1/oidc/callback"
        exe = Path(bin_dir) / "master" / ("remoteflash_master" + EXE)
        log = Path(temp) / "master.log"
        master = start_process(stack, [str(exe), "--mode", "enterprise", "--deployment-id", "enterprise-oidc-test",
            "--port", str(relay), "--public-addr", loopback(public_port), "--admin-addr", loopback(admin_port),
            "--account-dir", str(Path(temp) / "account"), "--forwarder-secret", "test-worker",
            "--admin-key", "test-admin", "--oidc-issuer", issuer, "--oidc-client", "rf-client",
            "--oidc-redirect", redirect, "--oidc-admin-origin", private],
            log=log, env={**os.environ, "REMOTEFLASH_POSTGRES": postgres})
        def api(path, method="GET", body=None, token=None, key=False, admin=True, extra=None):
            headers = extra or {}
            if token:
                headers["Authorization"] = "Bearer " + token
            if key:
                headers["X-Admin-Key"] = "test-admin"
            return http_json((private if admin else customer) + path, method, body, headers, accept_error=True)

        def begin(subject, browser=False, **overrides):
            endpoint = "/admin/v1/session/start" if browser else "/v1/oidc/start"
            status, start = api(endpoint, "POST", {}, admin=browser, extra={"Origin": private})
            assert status == 200, start
            params = parse_qs(urlsplit(start["url"]).query)
            code = f"new-code-{begin.counter}"
            begin.counter += 1
            codes[code] = (params, subject, overrides)
            return start, params, code

        begin.counter = 1

        def approve(start, params, code):
            approval = browser_callback(redirect, params, code)
            body = urlencode({"approval": approval, "confirmation": start["confirmation"]}).encode()
            with urlopen(Request(redirect, data=body), timeout=5) as response:
                assert response.status == 200

        def login(subject):
            start, params, code = begin(subject)
            pending = Request(customer + "/v1/oidc/poll", data=json.dumps({"poll": start["poll"]}).encode(),
                              headers={"Content-Type": "application/json"})
            with urlopen(pending, timeout=5) as response:
                assert response.status == 204
            approve(start, params, code)
            status, user = api("/v1/oidc/poll", "POST", {"poll": start["poll"]}, admin=False)
            assert status == 200, user
            assert api("/v1/oidc/poll", "POST", {"poll": start["poll"]}, admin=False)[0] == 401
            return user["token"]

        try:
            for port in (relay, public_port, admin_port):
                wait_port(port, master)
            with urlopen(private, timeout=5) as response:
                assert b'id="policy"' in response.read()
            with urlopen(private + "/enterprise.js", timeout=5) as response:
                assert b"refreshAudit" in response.read()
            assert api("/enterprise.js", admin=False)[0] == 404
            assert api("/v1/meta", admin=False)[1]["oidc"] is True
            assert api("/v1/login", "POST", {}, admin=False)[0] == 404
            suffix = str(time()).replace(".", "-")
            def org(subject):
                status, result = api("/admin/v1/orgs", "POST",
                    {"name": subject, "email": subject + "@example.com", "subject": subject}, key=True)
                assert status == 201, result
                return "/admin/v1/orgs/" + result["id"]
            alice, bob, viewer = (label + suffix for label in ("alice", "bob", "viewer"))
            mine, other = org(alice), org(bob)
            token = login(alice)
            assert api(mine + "/members", token=token)[0] == 200
            assert api(other + "/members", token=token)[0] == 403
            assert api(other + "/audit", token=token)[0] == 403
            assert api(mine + "/audit", token=token, admin=False)[0] == 404
            status, group = api(mine + "/groups/create", "POST", {"name": "Lab"}, token=token)
            assert status == 201
            status, member = api(mine + "/members/invite", "POST",
                {"email": viewer + "@example.com", "subject": viewer}, token=token)
            assert status == 201, member
            member_token = login(viewer)
            assert api(mine + "/members", token=member_token)[0] == 403
            assert api("/v1/enrollments", "POST", {}, token=member_token, admin=False)[0] == 403
            status, enrollment = api("/v1/enrollments", "POST", {"name": "Lab host"}, token=token, admin=False)
            assert status == 201
            host = HostIdentity(bin_dir)
            status, claim = api("/v1/claim", "POST",
                {"code": enrollment["code"], "host_key": base64.b64encode(host.public).decode()},
                admin=False)
            assert status == 201
            device_id = claim["device_id"]
            device_path = mine + "/devices/" + device_id
            group_path = mine + "/groups/" + group["id"] + "/members/" + member["id"]
            assert api(group_path, "PUT", {"state": "add"}, token=token)[0] == 200
            devices = "/v1/devices"
            ticket = devices + "/" + device_id + "/ticket"
            grant_path = f"/v2/devices/{device_id}/session-grants"
            grant_request = {"controller_key": base64.b64encode(host.public).decode()}
            assert api(grant_path, "POST", grant_request, admin=False)[0] == 401
            assert api(grant_path, "POST", grant_request, token=token)[0] == 404
            assert api(grant_path, "POST", grant_request, token=login(bob), admin=False)[0] == 403
            assert api(devices, token=member_token, admin=False)[1]["devices"] == []
            for permission in ("view", "control"):
                assert api(device_path + "/policy", "PUT", {"group": group["id"], "permission": permission},
                           token=token)[0] == 200
                assert api(devices, token=member_token, admin=False)[1]["devices"][0]["permission"] == permission
                assert api(ticket, "POST", {}, token=member_token, admin=False)[0] == (200 if permission == "control" else 403)
                status, result = api(grant_path, "POST", grant_request, token=member_token, admin=False)
                assert status == 201, result
                grant = base64.b64decode(result["grant"])
                assert len(grant) == 271 and grant[:5] == b"RFSG\x06"
                assert grant[69:85].hex() == mine.rsplit("/", 1)[1]
                assert grant[85:94] == device_id.encode()
                assert grant[94:126] == hashlib.sha256(host.public).digest()
                assert grant[142] == (1 if permission == "view" else 15)
                assert 0 < int.from_bytes(grant[151:159], "little") - int.from_bytes(grant[143:151], "little") <= 30
                assert grant[175:207] == host.public
            assert api(group_path, "PUT", {"state": "remove"}, token=token)[0] == 200
            assert api(ticket, "POST", {}, token=member_token, admin=False)[0] == 403
            assert api(grant_path, "POST", grant_request, token=member_token, admin=False)[0] == 403
            assert api(device_path + "/revoke", "POST", {}, token=token)[0] == 200
            assert api(grant_path, "POST", grant_request, token=token, admin=False)[0] == 403
            status, audit = api(mine + "/audit", token=token)
            assert status == 200 and {"oidc_login", "group_create", "enrollment_create"} <= {row["action"] for row in audit}
            for invalid in ({"nonce": "wrong"}, {"iss": "https://other.example.com"}, {"aud": "wrong"}):
                _, params, code = begin(alice, **invalid)
                status, _ = http_json(redirect + "?" + urlencode({"state": params["state"][0], "code": code}),
                                      accept_error=True)
                assert status == 401
            assert api("/admin/v1/session/start", "POST", {}, extra={"Origin": customer})[0] == 403
            start, params, code = begin(alice, browser=True)
            approve(start, params, code)
            body = json.dumps({"poll": start["poll"]}).encode()
            headers = {"Content-Type": "application/json", "Origin": private}
            with urlopen(Request(private + "/admin/v1/session/poll", data=body, headers=headers), timeout=5) as response:
                cookie = response.headers["Set-Cookie"]
            assert "httponly" in cookie.lower() and "secure" in cookie.lower() and "samesite=strict" in cookie.lower()
            headers = {"Cookie": cookie.split(";")[0]}
            assert api(mine + "/audit", extra=headers)[0] == 200
            assert api(mine + "/groups/create", "POST", {"name": "No origin"}, extra=headers)[0] == 403
        except BaseException:
            print(log.read_text(), file=sys.stderr)
            raise
    print("Mock OIDC issuer, PKCE, JWT claim validation, replay, cookie CSRF, organization isolation and group ACL passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
