package main

import (
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func openTestStore(t *testing.T, path string) *store {
	t.Helper()
	st, err := openStore(path)
	if err != nil {
		t.Fatal(err)
	}
	if st == nil {
		t.Fatal("openStore returned nil for a non-empty path")
	}
	t.Cleanup(func() { _ = st.Close() })
	return st
}

func testBinding(id string) [identityKeySize]byte {
	var key [identityKeySize]byte
	for i := range key {
		key[i] = byte(i) ^ byte(id[0])
	}
	return key
}

func TestStoreBindingsSurviveRestart(t *testing.T) {
	path := filepath.Join(t.TempDir(), "relay.db")
	st := openTestStore(t, path)
	key := testBinding("123456789")
	if err := st.saveBinding("123456789", key); err != nil {
		t.Fatal(err)
	}
	if err := st.saveBinding("223456789", key); err != nil {
		t.Fatal(err)
	}
	if err := st.deleteBinding("223456789"); err != nil {
		t.Fatal(err)
	}
	if err := st.Close(); err != nil {
		t.Fatal(err)
	}

	reopened := openTestStore(t, path)
	bindings, err := reopened.loadBindings()
	if err != nil {
		t.Fatal(err)
	}
	if len(bindings) != 1 || bindings["123456789"] != key {
		t.Fatalf("unexpected bindings: %+v", bindings)
	}
}

func TestStoreAuditSurvivesRestart(t *testing.T) {
	path := filepath.Join(t.TempDir(), "relay.db")
	st := openTestStore(t, path)
	if err := st.addAudit(auditEvent{Time: 10, Kind: "signup", Actor: "a@example.com", Detail: "account created"}); err != nil {
		t.Fatal(err)
	}
	if err := st.addAudit(auditEvent{Time: 11, Kind: "admin", Actor: "admin", Detail: "plan x=pro", Remote: "127.0.0.1"}); err != nil {
		t.Fatal(err)
	}
	if err := st.Close(); err != nil {
		t.Fatal(err)
	}

	reopened := openTestStore(t, path)
	events, err := reopened.recentAudit(0)
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 2 || events[0].Kind != "admin" || events[1].Kind != "signup" {
		t.Fatalf("unexpected audit events: %+v", events)
	}
}

func TestStoreImportsLegacyStateFile(t *testing.T) {
	path := filepath.Join(t.TempDir(), "master.state")
	key := testBinding("123456789")
	legacy := "123456789 " + hex.EncodeToString(key[:]) + "\n"
	if err := os.WriteFile(path, []byte(legacy), 0o600); err != nil {
		t.Fatal(err)
	}
	st := openTestStore(t, path)
	bindings, err := st.loadBindings()
	if err != nil {
		t.Fatal(err)
	}
	if len(bindings) != 1 || bindings["123456789"] != key {
		t.Fatalf("legacy bindings not imported: %+v", bindings)
	}
	if st != nil {
		var version int
		if err := st.db.QueryRow("PRAGMA user_version").Scan(&version); err != nil {
			t.Fatal(err)
		}
		if version != storeSchemaVersion {
			t.Fatalf("schema version = %d, want %d", version, storeSchemaVersion)
		}
	}
	if _, err := os.Stat(path + ".pre-sqlite"); err != nil {
		t.Fatalf("legacy state file was not preserved: %v", err)
	}
}

func TestStoreImportsLegacyStateFileWithExplicitDB(t *testing.T) {
	dir := t.TempDir()
	legacyPath := filepath.Join(dir, "master.state")
	key := testBinding("323456789")
	if err := os.WriteFile(legacyPath, []byte("323456789 "+hex.EncodeToString(key[:])+"\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	st := openTestStore(t, filepath.Join(dir, "relay.db"))
	if err := st.importLegacyStateFile(legacyPath); err != nil {
		t.Fatal(err)
	}
	bindings, err := st.loadBindings()
	if err != nil {
		t.Fatal(err)
	}
	if len(bindings) != 1 || bindings["323456789"] != key {
		t.Fatalf("explicit-db legacy import failed: %+v", bindings)
	}
	if _, err := os.Stat(legacyPath); !os.IsNotExist(err) {
		t.Fatalf("legacy state file should be moved aside, stat err = %v", err)
	}
}

func TestAccountImportsLegacyJSON(t *testing.T) {
	dir := t.TempDir()
	st := openTestStore(t, filepath.Join(dir, "relay.db"))

	salt := []byte("0123456789abcdef")
	userID := strings.Repeat("a", 32)
	legacy := newAccountData()
	legacy.Users[userID] = &accountUser{
		ID:                 userID,
		Email:              "legacy@example.com",
		PasswordSalt:       salt,
		PasswordHash:       pbkdf2SHA256([]byte("password123"), salt, 1000, 32),
		PasswordIterations: 1000,
		TenantID:           make([]byte, 16),
		Plan:               "free",
		CreatedAt:          1,
		Status:             "active",
	}
	raw, err := json.Marshal(legacy)
	if err != nil {
		t.Fatal(err)
	}
	jsonPath := filepath.Join(dir, accountDataFilename)
	if err := os.WriteFile(jsonPath, raw, 0o600); err != nil {
		t.Fatal(err)
	}

	svc, err := newAccountService(dir, 3600, st)
	if err != nil {
		t.Fatal(err)
	}
	if _, _, err := svc.login("legacy@example.com", "password123"); err != nil {
		t.Fatalf("imported account cannot log in: %v", err)
	}
	if _, err := os.Stat(jsonPath + ".imported"); err != nil {
		t.Fatalf("legacy account.json was not preserved: %v", err)
	}

	// A second start reads the database and does not re-import the backup.
	reopened, err := newAccountService(dir, 3600, st)
	if err != nil {
		t.Fatal(err)
	}
	if len(reopened.adminSnapshot().Users) != 1 {
		t.Fatalf("account import repeated or lost: %+v", reopened.adminSnapshot())
	}
}
