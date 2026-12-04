package main

import (
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
)

func newTestAccountService(t *testing.T) *accountService {
	t.Helper()
	dir := t.TempDir()
	st := openTestStore(t, filepath.Join(dir, "relay.db"))
	svc, err := newAccountService(dir, 3600, st)
	if err != nil {
		t.Fatal(err)
	}
	// Keep the test fast; each user record stores the iteration count it was
	// hashed with, so reopening with the default still verifies.
	svc.iterations = 1000
	return svc
}

func TestAccountLifecycle(t *testing.T) {
	svc := newTestAccountService(t)
	pub := svc.public

	owner, token, err := svc.signup("Owner@Example.com", "password123")
	if err != nil {
		t.Fatal(err)
	}
	if owner.Email != "owner@example.com" || owner.Plan != "free" || len(owner.TenantID) != 16 {
		t.Fatalf("unexpected user: %+v", owner)
	}
	if _, _, err := svc.signup("owner@example.com", "password123"); err == nil {
		t.Fatal("duplicate email accepted")
	}
	if _, _, err := svc.signup("bad", "password123"); err == nil {
		t.Fatal("invalid email accepted")
	}
	if _, _, err := svc.signup("short@example.com", "short"); err == nil {
		t.Fatal("short password accepted")
	}
	if _, _, err := svc.login("owner@example.com", "wrong-password"); err == nil {
		t.Fatal("wrong password accepted")
	}
	if _, ok := svc.userForToken(token); !ok {
		t.Fatal("issued token rejected")
	}
	if _, ok := svc.userForToken("nope"); ok {
		t.Fatal("invalid token accepted")
	}

	code, err := svc.createEnrollment(owner.ID, "owner pc")
	if err != nil {
		t.Fatal(err)
	}
	hostKey := testHostKey()
	claim, err := svc.claim(strings.ToLower(code), hostKey, "123456789")
	if err != nil {
		t.Fatal(err)
	}
	if claim.DeviceID != "123456789" || claim.UserID != owner.ID || claim.Plan != "free" {
		t.Fatalf("unexpected claim: %+v", claim)
	}
	cert, err := base64.StdEncoding.DecodeString(claim.Cert)
	if err != nil || len(cert) != deviceCertSize {
		t.Fatalf("bad certificate: %d %v", len(cert), err)
	}
	if !ed25519.Verify(pub, cert[:deviceCertSignedSize], cert[deviceCertSignedSize:]) {
		t.Fatal("certificate signature does not verify")
	}
	decoded, ok := decodeDeviceCert(cert)
	if !ok || decoded.deviceID != claim.DeviceID || decoded.maxBitrate != 3 {
		t.Fatalf("certificate decode failed: %+v", decoded)
	}
	if _, err := svc.claim(code, hostKey, ""); err == nil {
		t.Fatal("used enrollment accepted")
	}

	// The refresh credential is bound to the host key.
	badKey := append([]byte(nil), hostKey...)
	badKey[0] ^= 1
	if _, err := svc.refreshCert(claim.DeviceID, claim.RefreshToken, badKey); err == nil {
		t.Fatal("refresh accepted a different host key")
	}
	refreshed, err := svc.refreshCert(claim.DeviceID, claim.RefreshToken, hostKey)
	if err != nil {
		t.Fatal(err)
	}
	if refreshed["device_id"] != claim.DeviceID || refreshed["plan"] != "free" {
		t.Fatalf("unexpected refresh result: %+v", refreshed)
	}

	devices := svc.devicesFor(owner.ID)
	if len(devices) != 1 || !devices[0].Owner || devices[0].DeviceID != claim.DeviceID {
		t.Fatalf("unexpected device list: %+v", devices)
	}

	ticketResult, err := svc.ticketFor(owner.ID, claim.DeviceID)
	if err != nil {
		t.Fatal(err)
	}
	ticket, err := base64.StdEncoding.DecodeString(ticketResult["ticket"].(string))
	if err != nil || len(ticket) != sessionTicketSize {
		t.Fatalf("bad ticket: %d %v", len(ticket), err)
	}
	if !ed25519.Verify(pub, ticket[:sessionTicketSignedSize], ticket[sessionTicketSignedSize:]) {
		t.Fatal("ticket signature does not verify")
	}
	decodedTicket, ok := decodeSessionTicket(ticket)
	if !ok || decodedTicket.deviceID != claim.DeviceID || decodedTicket.maxBitrate != 3 {
		t.Fatalf("ticket decode failed: %+v", decodedTicket)
	}

	// A second account cannot read the device until it is shared.
	guest, guestToken, err := svc.signup("guest@example.com", "password123")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := svc.ticketFor(guest.ID, claim.DeviceID); err == nil {
		t.Fatal("unshared device ticket accepted")
	}
	if err := svc.share(owner.ID, claim.DeviceID, "guest@example.com", "view"); err != nil {
		t.Fatal(err)
	}
	shared := svc.devicesFor(guest.ID)
	if len(shared) != 1 || shared[0].Owner || shared[0].Permission != "view" {
		t.Fatalf("unexpected shared device list: %+v", shared)
	}
	if _, err := svc.ticketFor(guest.ID, claim.DeviceID); err != nil {
		t.Fatalf("shared ticket rejected: %v", err)
	}
	if err := svc.share(owner.ID, claim.DeviceID, "missing@example.com", "view"); err == nil {
		t.Fatal("share with an unknown account accepted")
	}
	if err := svc.share(owner.ID, claim.DeviceID, "guest@example.com", "admin"); err == nil {
		t.Fatal("invalid permission accepted")
	}

	// Admin operations and session revocation.
	snapshot := svc.adminSnapshot()
	if len(snapshot.Users) != 2 || len(snapshot.Devices) != 1 {
		t.Fatalf("unexpected admin snapshot: %+v", snapshot)
	}
	if err := svc.setPlan(owner.ID, "pro"); err != nil {
		t.Fatal(err)
	}
	planUser, ok := svc.userForToken(token)
	if !ok || planUser.Plan != "pro" {
		t.Fatalf("plan change not visible: %+v", planUser)
	}
	proTicket, err := svc.ticketFor(owner.ID, claim.DeviceID)
	if err != nil {
		t.Fatal(err)
	}
	proTicketBytes, _ := base64.StdEncoding.DecodeString(proTicket["ticket"].(string))
	proDecoded, ok := decodeSessionTicket(proTicketBytes)
	if !ok || proDecoded.maxBitrate != 30 {
		t.Fatalf("plan bitrate not applied: %+v", proDecoded)
	}
	if err := svc.setStatus(guest.ID, "disabled"); err != nil {
		t.Fatal(err)
	}
	if _, ok := svc.userForToken(guestToken); ok {
		t.Fatal("disabled account kept its session")
	}
	if _, _, err := svc.login("guest@example.com", "password123"); err == nil {
		t.Fatal("disabled account logged in")
	}
	if err := svc.deleteDevice(claim.DeviceID); err != nil {
		t.Fatal(err)
	}
	if _, err := svc.ticketFor(owner.ID, claim.DeviceID); err == nil {
		t.Fatal("deleted device still issues tickets")
	}
	if err := svc.logout(token); err != nil {
		t.Fatal(err)
	}
	if _, ok := svc.userForToken(token); ok {
		t.Fatal("logged out token still valid")
	}

	// State survives a restart, and the key file is reused.
	if err := svc.store.Close(); err != nil {
		t.Fatal(err)
	}
	reopened, err := newAccountService(svc.dir, 3600, openTestStore(t, svc.store.path))
	if err != nil {
		t.Fatal(err)
	}
	if !reopened.public.Equal(pub) {
		t.Fatal("account key changed across restart")
	}
	if _, _, err := reopened.login("owner@example.com", "password123"); err != nil {
		t.Fatalf("login after restart failed: %v", err)
	}
	if len(reopened.adminSnapshot().Users) != 2 {
		t.Fatal("users were not persisted")
	}
}

func TestAccountRevocation(t *testing.T) {
	svc := newTestAccountService(t)
	owner, _, err := svc.signup("revoke@example.com", "password123")
	if err != nil {
		t.Fatal(err)
	}
	hostKey := testHostKey()
	code, err := svc.createEnrollment(owner.ID, "revoked pc")
	if err != nil {
		t.Fatal(err)
	}
	claim, err := svc.claim(code, hostKey, "223456789")
	if err != nil {
		t.Fatal(err)
	}
	cert, err := base64.StdEncoding.DecodeString(claim.Cert)
	if err != nil {
		t.Fatal(err)
	}
	certInfo, ok := decodeDeviceCert(cert)
	if !ok {
		t.Fatal("cannot decode device certificate")
	}
	ticketResult, err := svc.ticketFor(owner.ID, claim.DeviceID)
	if err != nil {
		t.Fatal(err)
	}
	ticketBytes, err := base64.StdEncoding.DecodeString(ticketResult["ticket"].(string))
	if err != nil {
		t.Fatal(err)
	}
	ticket, ok := decodeSessionTicket(ticketBytes)
	if !ok {
		t.Fatal("cannot decode session ticket")
	}
	if svc.revokedCert(certInfo.deviceID, certInfo.tenantID[:], certInfo.issuedAt) {
		t.Fatal("fresh certificate reported revoked")
	}
	if svc.revokedTicket(ticket.deviceID, ticket.userID[:], ticket.tenantID[:], ticket.issuedAt) {
		t.Fatal("fresh ticket reported revoked")
	}

	// Deleting the device invalidates the certificate and every ticket that
	// was issued for it before the deletion.
	if err := svc.deleteDevice(claim.DeviceID); err != nil {
		t.Fatal(err)
	}
	if !svc.revokedCert(certInfo.deviceID, certInfo.tenantID[:], certInfo.issuedAt) {
		t.Fatal("deleted device certificate still accepted")
	}
	if !svc.revokedTicket(ticket.deviceID, ticket.userID[:], ticket.tenantID[:], ticket.issuedAt) {
		t.Fatal("ticket for a deleted device still accepted")
	}

	// Re-claiming the same id issues fresh credentials. A cutoff covers the
	// whole second of the change (wire timestamps are seconds), so a
	// credential minted in that same second may transiently report revoked;
	// anything issued after the cutoff second is accepted.
	code, err = svc.createEnrollment(owner.ID, "reclaimed pc")
	if err != nil {
		t.Fatal(err)
	}
	claim, err = svc.claim(code, hostKey, claim.DeviceID)
	if err != nil {
		t.Fatal(err)
	}
	cert, err = base64.StdEncoding.DecodeString(claim.Cert)
	if err != nil {
		t.Fatal(err)
	}
	certInfo, ok = decodeDeviceCert(cert)
	if !ok {
		t.Fatal("cannot decode reclaimed certificate")
	}
	later := uint64(accountNow() + 2)
	if svc.revokedCert(certInfo.deviceID, certInfo.tenantID[:], later) {
		t.Fatal("device revocation is permanent instead of a cutoff")
	}

	ticketResult, err = svc.ticketFor(owner.ID, claim.DeviceID)
	if err != nil {
		t.Fatal(err)
	}
	ticketBytes, err = base64.StdEncoding.DecodeString(ticketResult["ticket"].(string))
	if err != nil {
		t.Fatal(err)
	}
	ticket, ok = decodeSessionTicket(ticketBytes)
	if !ok {
		t.Fatal("cannot decode reclaimed ticket")
	}

	// Disabling the account invalidates outstanding tenant credentials and
	// blocks new enrolments, claims, refreshes and tickets.
	if err := svc.setStatus(owner.ID, "disabled"); err != nil {
		t.Fatal(err)
	}
	if !svc.revokedCert(certInfo.deviceID, certInfo.tenantID[:], certInfo.issuedAt) {
		t.Fatal("certificate of a disabled account still accepted")
	}
	if !svc.revokedTicket(ticket.deviceID, ticket.userID[:], ticket.tenantID[:], ticket.issuedAt) {
		t.Fatal("ticket of a disabled account still accepted")
	}
	code, err = svc.createEnrollment(owner.ID, "blocked pc")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := svc.claim(code, hostKey, ""); err == nil {
		t.Fatal("claim accepted for a disabled account")
	}
	if _, err := svc.refreshCert(claim.DeviceID, claim.RefreshToken, hostKey); err == nil {
		t.Fatal("certificate refresh accepted for a disabled account")
	}
	if _, err := svc.ticketFor(owner.ID, claim.DeviceID); err == nil {
		t.Fatal("ticket issued for a disabled account")
	}

	// Re-enabling allows credentials issued after the cutoff but does not
	// resurrect the ones revoked above.
	if err := svc.setStatus(owner.ID, "active"); err != nil {
		t.Fatal(err)
	}
	if _, err := svc.ticketFor(owner.ID, claim.DeviceID); err != nil {
		t.Fatalf("ticket after re-enable: %v", err)
	}
	later = uint64(accountNow() + 2)
	if svc.revokedTicket(ticket.deviceID, ticket.userID[:], ticket.tenantID[:], later) {
		t.Fatal("future ticket still revoked after re-enable")
	}
}

func TestAccountHTTP(t *testing.T) {
	svc := newTestAccountService(t)
	m := &master{cfg: config{adminKey: "test-admin"}, account: svc}
	m.audit.useStore(svc.store)

	do := func(method, path, body, token, admin string) *httptest.ResponseRecorder {
		t.Helper()
		var reader io.Reader
		if body != "" {
			reader = strings.NewReader(body)
		}
		req := httptest.NewRequest(method, path, reader)
		req.RemoteAddr = "192.0.2.10:1234"
		if token != "" {
			req.Header.Set("Authorization", "Bearer "+token)
		}
		if admin != "" {
			req.Header.Set("X-Admin-Key", admin)
		}
		rec := httptest.NewRecorder()
		m.handleAccount(rec, req)
		return rec
	}

	signup := do("POST", "/v1/signup", `{"email":"http@example.com","password":"password123"}`, "", "")
	if signup.Code != http.StatusCreated {
		t.Fatalf("signup = %d: %s", signup.Code, signup.Body.String())
	}
	var signupBody struct {
		Token string `json:"token"`
		User  struct {
			ID    string `json:"id"`
			Email string `json:"email"`
			Plan  string `json:"plan"`
		} `json:"user"`
	}
	if err := json.Unmarshal(signup.Body.Bytes(), &signupBody); err != nil {
		t.Fatal(err)
	}
	if signupBody.Token == "" || signupBody.User.Email != "http@example.com" {
		t.Fatalf("unexpected signup response: %s", signup.Body.String())
	}

	if rec := do("GET", "/v1/me", "", "", ""); rec.Code != http.StatusUnauthorized {
		t.Fatalf("me without token = %d", rec.Code)
	}
	if rec := do("GET", "/v1/me", "", signupBody.Token, ""); rec.Code != http.StatusOK {
		t.Fatalf("me = %d: %s", rec.Code, rec.Body.String())
	}

	enroll := do("POST", "/v1/enrollments", `{"name":"http pc"}`, signupBody.Token, "")
	if enroll.Code != http.StatusCreated {
		t.Fatalf("enrollment = %d: %s", enroll.Code, enroll.Body.String())
	}
	var enrollBody struct {
		Code string `json:"code"`
	}
	if err := json.Unmarshal(enroll.Body.Bytes(), &enrollBody); err != nil || enrollBody.Code == "" {
		t.Fatalf("unexpected enrollment: %s", enroll.Body.String())
	}

	hostKey := base64.StdEncoding.EncodeToString(testHostKey())
	claimBody := `{"code":"` + enrollBody.Code + `","host_key":"` + hostKey + `","device_id":"123456789"}`
	claim := do("POST", "/v1/claim", claimBody, "", "")
	if claim.Code != http.StatusCreated {
		t.Fatalf("claim = %d: %s", claim.Code, claim.Body.String())
	}

	ticket := do("POST", "/v1/devices/123456789/ticket", "", signupBody.Token, "")
	if ticket.Code != http.StatusOK {
		t.Fatalf("ticket = %d: %s", ticket.Code, ticket.Body.String())
	}

	if rec := do("GET", "/v1/admin/users", "", "", ""); rec.Code != http.StatusForbidden {
		t.Fatalf("admin without key = %d", rec.Code)
	}
	if rec := do("GET", "/v1/admin/users", "", "", "test-admin"); rec.Code != http.StatusOK {
		t.Fatalf("admin users = %d: %s", rec.Code, rec.Body.String())
	}

	// Five wrong passwords lock the email; the threshold attempt and the next
	// one are 429 with Retry-After, and the event is audited.
	for i := 0; i < loginEmailMaxFailures; i++ {
		rec := do("POST", "/v1/login", `{"email":"http@example.com","password":"wrong-password"}`, "", "")
		want := http.StatusUnauthorized
		if i == loginEmailMaxFailures-1 {
			want = http.StatusTooManyRequests
		}
		if rec.Code != want {
			t.Fatalf("bad login %d = %d, want %d: %s", i, rec.Code, want, rec.Body.String())
		}
	}
	rec := do("POST", "/v1/login", `{"email":"http@example.com","password":"password123"}`, "", "")
	if rec.Code != http.StatusTooManyRequests || rec.Header().Get("Retry-After") == "" {
		t.Fatalf("blocked login = %d, retry-after %q", rec.Code, rec.Header().Get("Retry-After"))
	}

	if rec := do("POST", "/v1/admin/users/"+signupBody.User.ID+"/plan", `{"plan":"pro"}`, "", "test-admin"); rec.Code != http.StatusOK {
		t.Fatalf("admin plan = %d: %s", rec.Code, rec.Body.String())
	}
	events := m.audit.recent(0)
	kinds := map[string]bool{}
	for _, event := range events {
		kinds[event.Kind] = true
	}
	if !kinds["signup"] || !kinds["login_fail"] || !kinds["login_blocked"] || !kinds["admin"] {
		t.Fatalf("missing audit events: %+v", events)
	}
	foundPlan := false
	for _, event := range events {
		if event.Kind == "admin" && strings.Contains(event.Detail, "plan "+signupBody.User.ID+"=pro") {
			foundPlan = true
		}
	}
	if !foundPlan {
		t.Fatalf("admin plan audit missing: %+v", events)
	}
}
