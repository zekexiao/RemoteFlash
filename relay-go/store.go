package main

// SQLite persistence for the master. One database file holds the device id
// bindings, the built-in account control plane and the admin audit trail, so a
// deployment keeps a single volume and a single file to back up. The relay
// data plane never queries the database while forwarding traffic: it only
// reads the in-memory account snapshot and revocation cutoffs.
//
// The account tables are small (a self-hosted relay has hundreds, not
// millions, of rows), so accountService keeps its in-memory maps as the
// working set and saveAccount rewrites the tables in one transaction. That
// keeps every mutation all-or-nothing without teaching each account operation
// its own SQL statements.

import (
	"bytes"
	"database/sql"
	"encoding/hex"
	"errors"
	"fmt"
	"log"
	"os"
	"path/filepath"
	"strings"

	_ "modernc.org/sqlite"
)

const storeSchemaVersion = 1

// sqliteHeader is the magic prefix of an existing SQLite database file.
var sqliteHeader = []byte("SQLite format 3\x00")

type store struct {
	db   *sql.DB
	path string
}

const storeSchema = `
CREATE TABLE IF NOT EXISTS host_bindings (
	id       TEXT PRIMARY KEY,
	host_key BLOB NOT NULL
);

CREATE TABLE IF NOT EXISTS account_users (
	id                  TEXT PRIMARY KEY,
	email               TEXT NOT NULL UNIQUE,
	password_salt       BLOB NOT NULL,
	password_hash       BLOB NOT NULL,
	password_iterations INTEGER NOT NULL,
	tenant_id           BLOB NOT NULL,
	plan                TEXT NOT NULL,
	created_at          INTEGER NOT NULL,
	status              TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS account_sessions (
	token_hash TEXT PRIMARY KEY,
	user_id    TEXT NOT NULL,
	created_at INTEGER NOT NULL,
	expires_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS account_sessions_user ON account_sessions(user_id);

CREATE TABLE IF NOT EXISTS account_devices (
	device_id    TEXT PRIMARY KEY,
	host_key     BLOB NOT NULL,
	user_id      TEXT NOT NULL,
	name         TEXT NOT NULL,
	refresh_hash TEXT NOT NULL,
	created_at   INTEGER NOT NULL,
	last_seen    INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS account_devices_user ON account_devices(user_id);

CREATE TABLE IF NOT EXISTS account_enrollments (
	code_hash  TEXT PRIMARY KEY,
	user_id    TEXT NOT NULL,
	name       TEXT NOT NULL,
	created_at INTEGER NOT NULL,
	expires_at INTEGER NOT NULL,
	used       INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS account_shares (
	device_id  TEXT NOT NULL,
	user_id    TEXT NOT NULL,
	permission TEXT NOT NULL,
	PRIMARY KEY (device_id, user_id)
);

CREATE TABLE IF NOT EXISTS account_revocations (
	kind   TEXT NOT NULL,
	key    TEXT NOT NULL,
	cutoff INTEGER NOT NULL,
	PRIMARY KEY (kind, key)
);

CREATE TABLE IF NOT EXISTS audit_events (
	id     INTEGER PRIMARY KEY AUTOINCREMENT,
	time   INTEGER NOT NULL,
	kind   TEXT NOT NULL,
	actor  TEXT NOT NULL,
	detail TEXT NOT NULL,
	remote TEXT NOT NULL
);
`

// openStore opens (and migrates) the master database. An empty path disables
// persistence. A legacy text state file at the same path is imported and moved
// aside before SQLite takes over.
func openStore(path string) (*store, error) {
	if path == "" {
		return nil, nil
	}
	if dir := filepath.Dir(path); dir != "" && dir != "." {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return nil, fmt.Errorf("create database directory: %w", err)
		}
	}
	legacy, err := takeLegacyState(path)
	if err != nil {
		return nil, err
	}
	db, err := sql.Open("sqlite", path)
	if err != nil {
		return nil, fmt.Errorf("open database %s: %w", path, err)
	}
	// One connection serializes writers and keeps the PRAGMAs below attached
	// to the same connection for the lifetime of the process.
	db.SetMaxOpenConns(1)
	db.SetMaxIdleConns(1)
	for _, pragma := range []string{
		"PRAGMA busy_timeout = 5000",
		"PRAGMA journal_mode = WAL",
		"PRAGMA synchronous = NORMAL",
		"PRAGMA foreign_keys = OFF",
	} {
		if _, err := db.Exec(pragma); err != nil {
			_ = db.Close()
			return nil, fmt.Errorf("configure database %s: %w", path, err)
		}
	}
	st := &store{db: db, path: path}
	_ = os.Chmod(path, 0o600)
	if err := st.migrate(); err != nil {
		_ = db.Close()
		return nil, err
	}
	// SQLite creates the WAL/SHM sidecars with the process umask; they hold
	// the same account rows as the main file.
	for _, sidecar := range []string{path + "-wal", path + "-shm"} {
		_ = os.Chmod(sidecar, 0o600)
	}
	if len(legacy) > 0 {
		if err := st.importBindings(legacy); err != nil {
			_ = db.Close()
			return nil, err
		}
		log.Printf("imported %d device id bindings into %s", len(legacy), path)
	}
	return st, nil
}

func (s *store) Close() error {
	if s == nil || s.db == nil {
		return nil
	}
	return s.db.Close()
}

func (s *store) migrate() error {
	var version int
	if err := s.db.QueryRow("PRAGMA user_version").Scan(&version); err != nil {
		return fmt.Errorf("read database schema version: %w", err)
	}
	if version > storeSchemaVersion {
		return fmt.Errorf("database %s uses schema version %d, newer than this binary (%d)",
			s.path, version, storeSchemaVersion)
	}
	if version == storeSchemaVersion {
		return nil
	}
	tx, err := s.db.Begin()
	if err != nil {
		return err
	}
	defer func() { _ = tx.Rollback() }()
	if _, err := tx.Exec(storeSchema); err != nil {
		return fmt.Errorf("create database schema: %w", err)
	}
	if _, err := tx.Exec(fmt.Sprintf("PRAGMA user_version = %d", storeSchemaVersion)); err != nil {
		return fmt.Errorf("record database schema version: %w", err)
	}
	return tx.Commit()
}

// takeLegacyState imports a pre-SQLite text binding file. It moves the file to
// <path>.pre-sqlite so SQLite can create the database at the original path and
// a failed migration never destroys the old data.
func takeLegacyState(path string) (map[string][identityKeySize]byte, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, fmt.Errorf("read legacy state %s: %w", path, err)
	}
	if len(data) == 0 || bytes.HasPrefix(data, sqliteHeader) {
		return nil, nil
	}
	bindings := parseLegacyBindings(data)
	backup := uniqueBackupName(path, ".pre-sqlite")
	if err := os.Rename(path, backup); err != nil {
		return nil, fmt.Errorf("move legacy state %s to %s: %w", path, backup, err)
	}
	log.Printf("moved legacy state file to %s", backup)
	return bindings, nil
}

// importLegacyStateFile imports bindings from a text state file that is not
// the database path itself, for deployments that keep using --state-file as
// the old path while pointing --db somewhere else.
func (s *store) importLegacyStateFile(path string) error {
	data, err := os.ReadFile(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		return err
	}
	if len(data) == 0 || bytes.HasPrefix(data, sqliteHeader) {
		return nil
	}
	bindings := parseLegacyBindings(data)
	if err := s.importBindings(bindings); err != nil {
		return err
	}
	backup := uniqueBackupName(path, ".pre-sqlite")
	if err := os.Rename(path, backup); err != nil {
		return fmt.Errorf("move legacy state %s to %s: %w", path, backup, err)
	}
	log.Printf("imported %d device id bindings from %s (backup %s)", len(bindings), path, backup)
	return nil
}

func uniqueBackupName(path, suffix string) string {
	candidate := path + suffix
	for i := 1; i < 100; i++ {
		if _, err := os.Stat(candidate); os.IsNotExist(err) {
			return candidate
		}
		candidate = fmt.Sprintf("%s.%d%s", path, i, suffix)
	}
	return candidate
}

func parseLegacyBindings(data []byte) map[string][identityKeySize]byte {
	bindings := make(map[string][identityKeySize]byte)
	for _, line := range strings.Split(string(data), "\n") {
		fields := strings.Fields(line)
		if len(fields) != 2 || !validID(fields[0]) {
			continue
		}
		raw, err := hex.DecodeString(fields[1])
		if err != nil || len(raw) != identityKeySize {
			continue
		}
		var key [identityKeySize]byte
		copy(key[:], raw)
		bindings[fields[0]] = key
	}
	return bindings
}

func (s *store) importBindings(bindings map[string][identityKeySize]byte) error {
	tx, err := s.db.Begin()
	if err != nil {
		return err
	}
	defer func() { _ = tx.Rollback() }()
	var existing int
	if err := tx.QueryRow("SELECT COUNT(*) FROM host_bindings").Scan(&existing); err != nil {
		return err
	}
	if existing > 0 {
		return nil
	}
	for id, key := range bindings {
		if _, err := tx.Exec("INSERT INTO host_bindings (id, host_key) VALUES (?, ?)", id, key[:]); err != nil {
			return err
		}
	}
	return tx.Commit()
}

func (s *store) loadBindings() (map[string][identityKeySize]byte, error) {
	rows, err := s.db.Query("SELECT id, host_key FROM host_bindings")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make(map[string][identityKeySize]byte)
	for rows.Next() {
		var id string
		var raw []byte
		if err := rows.Scan(&id, &raw); err != nil {
			return nil, err
		}
		if len(raw) != identityKeySize || !validID(id) {
			continue
		}
		var key [identityKeySize]byte
		copy(key[:], raw)
		out[id] = key
	}
	return out, rows.Err()
}

func (s *store) saveBinding(id string, key [identityKeySize]byte) error {
	_, err := s.db.Exec("INSERT INTO host_bindings (id, host_key) VALUES (?, ?) "+
		"ON CONFLICT(id) DO UPDATE SET host_key = excluded.host_key", id, key[:])
	return err
}

func (s *store) deleteBinding(id string) error {
	_, err := s.db.Exec("DELETE FROM host_bindings WHERE id = ?", id)
	return err
}

// loadAccount returns the stored account tables. found is false when the
// database has never held account data, which is what triggers the one-time
// account.json import.
func (s *store) loadAccount() (accountData, bool, error) {
	data := newAccountData()
	found := false

	users, err := s.db.Query(`SELECT id, email, password_salt, password_hash,
		password_iterations, tenant_id, plan, created_at, status FROM account_users`)
	if err != nil {
		return data, false, err
	}
	for users.Next() {
		user := &accountUser{}
		var salt, hash, tenant []byte
		if err := users.Scan(&user.ID, &user.Email, &salt, &hash, &user.PasswordIterations,
			&tenant, &user.Plan, &user.CreatedAt, &user.Status); err != nil {
			users.Close()
			return data, false, err
		}
		user.PasswordSalt = append([]byte(nil), salt...)
		user.PasswordHash = append([]byte(nil), hash...)
		user.TenantID = append([]byte(nil), tenant...)
		data.Users[user.ID] = user
		found = true
	}
	if err := users.Err(); err != nil {
		users.Close()
		return data, false, err
	}
	users.Close()

	sessions, err := s.db.Query("SELECT token_hash, user_id, created_at, expires_at FROM account_sessions")
	if err != nil {
		return data, false, err
	}
	for sessions.Next() {
		var hash string
		session := &accountSession{}
		if err := sessions.Scan(&hash, &session.UserID, &session.CreatedAt, &session.ExpiresAt); err != nil {
			sessions.Close()
			return data, false, err
		}
		data.Sessions[hash] = session
		found = true
	}
	if err := sessions.Err(); err != nil {
		sessions.Close()
		return data, false, err
	}
	sessions.Close()

	devices, err := s.db.Query(`SELECT device_id, host_key, user_id, name, refresh_hash,
		created_at, last_seen FROM account_devices`)
	if err != nil {
		return data, false, err
	}
	for devices.Next() {
		device := &accountDevice{}
		var hostKey []byte
		if err := devices.Scan(&device.DeviceID, &hostKey, &device.UserID, &device.Name,
			&device.RefreshHash, &device.CreatedAt, &device.LastSeen); err != nil {
			devices.Close()
			return data, false, err
		}
		device.HostKey = append([]byte(nil), hostKey...)
		data.Devices[device.DeviceID] = device
		found = true
	}
	if err := devices.Err(); err != nil {
		devices.Close()
		return data, false, err
	}
	devices.Close()

	enrollments, err := s.db.Query(`SELECT code_hash, user_id, name, created_at, expires_at,
		used FROM account_enrollments`)
	if err != nil {
		return data, false, err
	}
	for enrollments.Next() {
		var hash string
		var used int
		enrollment := &accountEnrollment{}
		if err := enrollments.Scan(&hash, &enrollment.UserID, &enrollment.Name,
			&enrollment.CreatedAt, &enrollment.ExpiresAt, &used); err != nil {
			enrollments.Close()
			return data, false, err
		}
		enrollment.Used = used != 0
		data.Enrollments[hash] = enrollment
		found = true
	}
	if err := enrollments.Err(); err != nil {
		enrollments.Close()
		return data, false, err
	}
	enrollments.Close()

	shares, err := s.db.Query("SELECT device_id, user_id, permission FROM account_shares")
	if err != nil {
		return data, false, err
	}
	for shares.Next() {
		var deviceID, userID, permission string
		if err := shares.Scan(&deviceID, &userID, &permission); err != nil {
			shares.Close()
			return data, false, err
		}
		data.Shares[shareKey(deviceID, userID)] = permission
		found = true
	}
	if err := shares.Err(); err != nil {
		shares.Close()
		return data, false, err
	}
	shares.Close()

	revocations, err := s.db.Query("SELECT kind, key, cutoff FROM account_revocations")
	if err != nil {
		return data, false, err
	}
	for revocations.Next() {
		var kind, key string
		var cutoff int64
		if err := revocations.Scan(&kind, &key, &cutoff); err != nil {
			revocations.Close()
			return data, false, err
		}
		switch kind {
		case "device":
			data.RevokedDevices[key] = cutoff
		case "tenant":
			data.RevokedTenants[key] = cutoff
		case "user":
			data.RevokedUsers[key] = cutoff
		}
		found = true
	}
	if err := revocations.Err(); err != nil {
		revocations.Close()
		return data, false, err
	}
	revocations.Close()

	return data, found, nil
}

func (s *store) saveAccount(data *accountData) error {
	tx, err := s.db.Begin()
	if err != nil {
		return err
	}
	defer func() { _ = tx.Rollback() }()

	for _, table := range []string{
		"account_users", "account_sessions", "account_devices",
		"account_enrollments", "account_shares", "account_revocations",
	} {
		if _, err := tx.Exec("DELETE FROM " + table); err != nil {
			return err
		}
	}

	userStmt, err := tx.Prepare(`INSERT INTO account_users
		(id, email, password_salt, password_hash, password_iterations, tenant_id, plan, created_at, status)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`)
	if err != nil {
		return err
	}
	defer userStmt.Close()
	for _, user := range data.Users {
		if _, err := userStmt.Exec(user.ID, user.Email, user.PasswordSalt, user.PasswordHash,
			user.PasswordIterations, user.TenantID, user.Plan, user.CreatedAt, user.Status); err != nil {
			return err
		}
	}

	sessionStmt, err := tx.Prepare(`INSERT INTO account_sessions
		(token_hash, user_id, created_at, expires_at) VALUES (?, ?, ?, ?)`)
	if err != nil {
		return err
	}
	defer sessionStmt.Close()
	for hash, session := range data.Sessions {
		if _, err := sessionStmt.Exec(hash, session.UserID, session.CreatedAt, session.ExpiresAt); err != nil {
			return err
		}
	}

	deviceStmt, err := tx.Prepare(`INSERT INTO account_devices
		(device_id, host_key, user_id, name, refresh_hash, created_at, last_seen)
		VALUES (?, ?, ?, ?, ?, ?, ?)`)
	if err != nil {
		return err
	}
	defer deviceStmt.Close()
	for _, device := range data.Devices {
		if _, err := deviceStmt.Exec(device.DeviceID, device.HostKey, device.UserID, device.Name,
			device.RefreshHash, device.CreatedAt, device.LastSeen); err != nil {
			return err
		}
	}

	enrollStmt, err := tx.Prepare(`INSERT INTO account_enrollments
		(code_hash, user_id, name, created_at, expires_at, used) VALUES (?, ?, ?, ?, ?, ?)`)
	if err != nil {
		return err
	}
	defer enrollStmt.Close()
	for hash, enrollment := range data.Enrollments {
		used := 0
		if enrollment.Used {
			used = 1
		}
		if _, err := enrollStmt.Exec(hash, enrollment.UserID, enrollment.Name,
			enrollment.CreatedAt, enrollment.ExpiresAt, used); err != nil {
			return err
		}
	}

	shareStmt, err := tx.Prepare(`INSERT INTO account_shares
		(device_id, user_id, permission) VALUES (?, ?, ?)`)
	if err != nil {
		return err
	}
	defer shareStmt.Close()
	for key, permission := range data.Shares {
		deviceID, userID, ok := strings.Cut(key, "/")
		if !ok {
			continue
		}
		if _, err := shareStmt.Exec(deviceID, userID, permission); err != nil {
			return err
		}
	}

	revokeStmt, err := tx.Prepare(`INSERT INTO account_revocations
		(kind, key, cutoff) VALUES (?, ?, ?)`)
	if err != nil {
		return err
	}
	defer revokeStmt.Close()
	revocations := []struct {
		kind   string
		values map[string]int64
	}{
		{"device", data.RevokedDevices},
		{"tenant", data.RevokedTenants},
		{"user", data.RevokedUsers},
	}
	for _, group := range revocations {
		for key, cutoff := range group.values {
			if _, err := revokeStmt.Exec(group.kind, key, cutoff); err != nil {
				return err
			}
		}
	}

	return tx.Commit()
}

func (s *store) addAudit(e auditEvent) error {
	_, err := s.db.Exec(`INSERT INTO audit_events (time, kind, actor, detail, remote)
		VALUES (?, ?, ?, ?, ?)`, e.Time, e.Kind, e.Actor, e.Detail, e.Remote)
	return err
}

func (s *store) auditCount() (int, error) {
	var count int
	err := s.db.QueryRow("SELECT COUNT(*) FROM audit_events").Scan(&count)
	return count, err
}

// pruneAudit keeps the newest `keep` events. The subquery walks the primary
// key backwards, so the delete cost is proportional to the excess rows.
func (s *store) pruneAudit(keep int) error {
	_, err := s.db.Exec(`DELETE FROM audit_events WHERE id <= (
		SELECT id FROM audit_events ORDER BY id DESC LIMIT 1 OFFSET ?)`, keep)
	return err
}

func (s *store) recentAudit(limit int) ([]auditEvent, error) {
	if limit <= 0 || limit > auditMaxEvents {
		limit = auditMaxEvents
	}
	rows, err := s.db.Query(`SELECT time, kind, actor, detail, remote
		FROM audit_events ORDER BY id DESC LIMIT ?`, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]auditEvent, 0, limit)
	for rows.Next() {
		var e auditEvent
		if err := rows.Scan(&e.Time, &e.Kind, &e.Actor, &e.Detail, &e.Remote); err != nil {
			return nil, err
		}
		out = append(out, e)
	}
	return out, rows.Err()
}

var errNoStore = errors.New("persistence is disabled")
