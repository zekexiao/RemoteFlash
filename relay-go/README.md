# remoteflash_master (Go)

Discovery, registration, pairing, the admin console and the optional account
control plane for remoteflash. Wire compatible with the C++ host, client,
session layer and `relay/forwarder_main.cpp`.

## Run

```bash
go run . --port 47810 --db ./relay-data/relay.db \
  --forwarder-secret "$REMOTEFLASH_FORWARDER_SECRET" \
  --account-dir ./relay-data/account \
  --admin-addr 127.0.0.1:8081 --admin-key "$REMOTEFLASH_ADMIN_KEY"
```

Flags:

| Flag | Meaning |
|---|---|
| `--port` | UDP + TCP discovery port (default 47810); NAT probe uses +2 |
| `--forwarder-secret` | authenticates `ForwarderHello` |
| `--access-key` | deployment access key for `Register`/`LookupId` (ignored when account mode is on) |
| `--token-secret` | HMAC for pairing tokens; defaults to `--forwarder-secret` |
| `--account-dir` | enable the built-in account control plane and account auth; empty disables |
| `--ticket-ttl` | session ticket lifetime in seconds (default 3600) |
| `--account-pubkey` / `--account-pubkey-file` | verify certificates/tickets signed elsewhere; not needed with `--account-dir` |
| `--db` | SQLite database path; overrides `--state-file` |
| `--state-file` | default database path; a text-format file there is imported |
| `--forget-id <id>` | remove a binding and exit |
| `--admin-addr` | admin console and account API listen address (default loopback `127.0.0.1:8081`; empty disables) |
| `--admin-key` | bearer key; required for non-loopback admin addresses |

## Admin console and account API

Open `http://127.0.0.1:8081/` and enter `--admin-key`. The page is embedded from
`admin.html` and stores the key only in `localStorage`. Relay API:

- `GET /api/status` — uptime, counts, UDP/TCP hosts and forwarders.
- `GET /api/audit` — newest security events first: logins, login blocks and
  admin mutations (stored in SQLite, newest 2048 kept).
- `POST /api/forget-id` — `{ "id": "123456789" }`.
- `GET /v1/admin/users`, `POST /v1/admin/users/{id}/plan|status`,
  `DELETE /v1/admin/devices/{id}`, `GET /v1/admin/stats` — account management,
  protected by the same admin key.

With `--account-dir`, the same listener also serves the public account API used
by the Windows and Android clients: `/v1/signup`, `/v1/login`, `/v1/enrollments`,
`/v1/claim`, `/v1/devices`, `/v1/devices/{id}/ticket`, `/v1/devices/{id}/share`,
`/v1/devices/refresh`, `/v1/me` and `/v1/logout`. Repeated login failures are
throttled in-process per email and per source address (429 with
`Retry-After`). Deleting a device or disabling an account records a revocation
cutoff, and the master rejects certificates/tickets issued before it. Put the
listener behind an HTTPS reverse proxy in production; the data plane never
calls these endpoints.

If `--admin-addr` is not loopback, `--admin-key` is mandatory. Keep it on
loopback in production and use an SSH tunnel or an authenticated reverse proxy.

## Database

One SQLite database holds everything that survives a restart: the
`device id → host identity key` bindings, the built-in account control plane
(users, sessions, devices, enrollment codes, shares and revocation cutoffs) and
the newest 2048 admin audit events. `--db` selects the file and defaults to
`--state-file`, so existing deployments keep their path; setting both to empty
disables persistence. The master opens it in WAL mode and versions the schema
with `PRAGMA user_version`; a database written by a newer binary is refused
instead of being modified.

Upgrading is automatic. A `--state-file` that is not a SQLite database is
imported and moved to `<path>.pre-sqlite`. If you switch to an explicit `--db`
path, pass the old `--state-file` once so its bindings are imported too. A
legacy `account.json` in `--account-dir` is imported once and renamed to
`account.json.imported`; keep that file as a rollback copy.

## Account data

`--account-dir` holds the signing key files:

- `account.ed25519` — raw 32-byte ed25519 seed, mode 0600. Keep it secret.
- `account.pub` — base64 public key, printed at startup.

The key format matches the retired Python service, so pointing `--account-dir`
at its old data directory keeps existing certificates and tickets valid. The
old `account.db` SQLite store is not imported: users sign up again and devices
claim new certificates with a fresh enrollment code.

## Wire compatibility

`protocol.go` mirrors `core/include/remoteflash/relay_protocol.h` and
`relay_auth.h`:

- `TFR3`, u16 little-endian TCP framing.
- AccessKey: SHA-256(key) + HMAC-SHA256 over the message, auth header, and 16-byte nonce. The master discards duplicates within the timestamp window.
- Account registration: the host appends a 16-byte nonce and signs the entire preceding registration with its Ed25519 identity key. The master requires a timestamp within 30 seconds and discards duplicate proofs.
- Account: ed25519-signed 140-byte device certificate / 144-byte session ticket.
- Relay token: SHA-256(secret) + HMAC-SHA256.
- ForwarderHello: HMAC-SHA256 with the raw forwarder secret and a 5-minute window.

Run `go test ./...` after protocol changes. CTest also runs `relay_go_unit`,
`relay_tcp_e2e`, `relay_access_key_e2e`, `account_e2e` and `admin_e2e`.
