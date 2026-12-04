package main

// Built-in account control plane. It replaces the standalone Python service in
// account/: accounts, enrollments, device certificates, device lists, shares
// and session tickets are served by remoteflash_master on the admin HTTP
// listener. The relay data plane still verifies signed certificates and
// tickets only; it never queries the account store while forwarding traffic.
//
// The ed25519 key is stored as a raw 32-byte seed in account.ed25519, which is
// the same format account/server.py wrote, so an existing key directory can be
// reused. Users, sessions, devices, enrollments and shares live in the master
// SQLite database (see store.go); a legacy account.json in the directory is
// imported once and moved aside. The old Python account.db is still not
// imported.

import (
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"
	"unicode/utf8"
)

const (
	accountTicketTTL         = 3600
	accountSessionTTL        = 30 * 24 * 3600
	accountEnrollTTL         = 10 * 60
	accountDeviceCertTTL     = 90 * 24 * 3600
	accountDefaultIterations = 210_000
	accountMaxBody           = 64 << 10
	accountMaxEmailLen       = 254
	accountMaxNameLen        = 64
	accountMaxPasswordLen    = 128
	accountMinPasswordLen    = 8
	accountKeyFilename       = "account.ed25519"
	accountPublicFilename    = "account.pub"
	accountDataFilename      = "account.json"
)

var (
	accountEmailPattern  = regexp.MustCompile(`^[^@\s]+@[^@\s]+\.[^@\s]+$`)
	accountUserIDPattern = regexp.MustCompile(`^[0-9a-f]{32}$`)
)

type accountPlan struct {
	maxDevices     int
	maxBitrateMbps uint16
}

var accountPlans = map[string]accountPlan{
	"free": {maxDevices: 2, maxBitrateMbps: 3},
	"pro":  {maxDevices: 20, maxBitrateMbps: 30},
}

type accountUser struct {
	ID                 string `json:"id"`
	Email              string `json:"email"`
	PasswordSalt       []byte `json:"password_salt"`
	PasswordHash       []byte `json:"password_hash"`
	PasswordIterations int    `json:"password_iterations"`
	TenantID           []byte `json:"tenant_id"`
	Plan               string `json:"plan"`
	CreatedAt          int64  `json:"created_at"`
	Status             string `json:"status"`
}

type accountSession struct {
	UserID    string `json:"user_id"`
	CreatedAt int64  `json:"created_at"`
	ExpiresAt int64  `json:"expires_at"`
}

type accountDevice struct {
	DeviceID    string `json:"device_id"`
	HostKey     []byte `json:"host_key"`
	UserID      string `json:"user_id"`
	Name        string `json:"name"`
	RefreshHash string `json:"refresh_hash"`
	CreatedAt   int64  `json:"created_at"`
	LastSeen    int64  `json:"last_seen"`
}

type accountEnrollment struct {
	UserID    string `json:"user_id"`
	Name      string `json:"name"`
	CreatedAt int64  `json:"created_at"`
	ExpiresAt int64  `json:"expires_at"`
	Used      bool   `json:"used"`
}

type accountData struct {
	Users       map[string]*accountUser       `json:"users"`
	Sessions    map[string]*accountSession    `json:"sessions"`
	Devices     map[string]*accountDevice     `json:"devices"`
	Enrollments map[string]*accountEnrollment `json:"enrollments"`
	// Keyed by deviceID + "/" + userID.
	Shares map[string]string `json:"shares"`
	// Revocation cutoffs (unix seconds). Signed certificates and tickets are
	// offline-verifiable, so the relay cannot learn about a deleted device or
	// a disabled account any other way: anything issued before the cutoff is
	// rejected even though its signature still verifies. Older entries are
	// pruned once every certificate they cover has expired.
	RevokedDevices map[string]int64 `json:"revoked_devices"`
	RevokedTenants map[string]int64 `json:"revoked_tenants"`
	RevokedUsers   map[string]int64 `json:"revoked_users"`
}

func newAccountData() accountData {
	return accountData{
		Users:          map[string]*accountUser{},
		Sessions:       map[string]*accountSession{},
		Devices:        map[string]*accountDevice{},
		Enrollments:    map[string]*accountEnrollment{},
		Shares:         map[string]string{},
		RevokedDevices: map[string]int64{},
		RevokedTenants: map[string]int64{},
		RevokedUsers:   map[string]int64{},
	}
}

func (d *accountData) ensureMaps() {
	if d.Users == nil {
		d.Users = map[string]*accountUser{}
	}
	if d.Sessions == nil {
		d.Sessions = map[string]*accountSession{}
	}
	if d.Devices == nil {
		d.Devices = map[string]*accountDevice{}
	}
	if d.Enrollments == nil {
		d.Enrollments = map[string]*accountEnrollment{}
	}
	if d.Shares == nil {
		d.Shares = map[string]string{}
	}
	if d.RevokedDevices == nil {
		d.RevokedDevices = map[string]int64{}
	}
	if d.RevokedTenants == nil {
		d.RevokedTenants = map[string]int64{}
	}
	if d.RevokedUsers == nil {
		d.RevokedUsers = map[string]int64{}
	}
}

type accountService struct {
	mu         sync.Mutex
	dir        string
	store      *store
	ticketTTL  int64
	iterations int
	private    ed25519.PrivateKey
	public     ed25519.PublicKey
	data       accountData
}

type accountError struct {
	status  int
	code    string
	message string
}

func (e *accountError) Error() string { return e.message }

func accountErr(status int, code, message string) error {
	return &accountError{status: status, code: code, message: message}
}

func newAccountService(dir string, ticketTTL int, st *store) (*accountService, error) {
	if dir == "" {
		return nil, errors.New("account directory is empty")
	}
	if st == nil {
		return nil, errors.New("account control plane requires a database")
	}
	if ticketTTL <= 0 {
		ticketTTL = accountTicketTTL
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("create account directory: %w", err)
	}
	private, public, err := loadAccountKey(dir)
	if err != nil {
		return nil, err
	}
	svc := &accountService{
		dir:        dir,
		store:      st,
		ticketTTL:  int64(ticketTTL),
		iterations: accountDefaultIterations,
		private:    private,
		public:     public,
		data:       newAccountData(),
	}
	data, found, err := st.loadAccount()
	if err != nil {
		return nil, fmt.Errorf("load account data from %s: %w", st.path, err)
	}
	svc.data = data
	if !found {
		if err := svc.importLegacyJSON(); err != nil {
			return nil, err
		}
	}
	if svc.pruneLocked() {
		if err := svc.saveLocked(); err != nil {
			log.Printf("cannot prune account data: %v", err)
		}
	}
	log.Printf("loaded %d account users from %s", len(svc.data.Users), st.path)
	return svc, nil
}

// importLegacyJSON moves users from the pre-SQLite account.json into the
// database once. The JSON file is kept as account.json.imported for rollback.
func (s *accountService) importLegacyJSON() error {
	path := filepath.Join(s.dir, accountDataFilename)
	raw, err := os.ReadFile(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		return fmt.Errorf("read legacy account data: %w", err)
	}
	legacy := newAccountData()
	if err := json.Unmarshal(raw, &legacy); err != nil {
		return fmt.Errorf("parse legacy account data %s: %w", path, err)
	}
	legacy.ensureMaps()
	s.data = legacy
	if err := s.saveLocked(); err != nil {
		return fmt.Errorf("import legacy account data: %w", err)
	}
	backup := path + ".imported"
	if err := os.Rename(path, backup); err != nil {
		log.Printf("cannot move legacy account data to %s: %v", backup, err)
	} else {
		log.Printf("imported legacy account data from %s (backup %s)", path, backup)
	}
	return nil
}

// prune drops expired sessions and enrollments plus revocation cutoffs whose
// credentials have all expired. Called periodically by the master sweeper.
func (s *accountService) prune() {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.pruneLocked() {
		if err := s.saveLocked(); err != nil {
			log.Printf("cannot prune account data: %v", err)
		}
	}
}

func (s *accountService) pruneLocked() bool {
	now := accountNow()
	changed := false
	for hash, session := range s.data.Sessions {
		if session.ExpiresAt <= now {
			delete(s.data.Sessions, hash)
			changed = true
		}
	}
	for hash, enrollment := range s.data.Enrollments {
		if enrollment.ExpiresAt <= now {
			delete(s.data.Enrollments, hash)
			changed = true
		}
	}
	// A deleted device only needs its cutoff until the longest-lived
	// certificate issued before it has expired.
	revokedBefore := now - accountDeviceCertTTL - 3600
	for deviceID, revokedAt := range s.data.RevokedDevices {
		if revokedAt < revokedBefore {
			delete(s.data.RevokedDevices, deviceID)
			changed = true
		}
	}
	return changed
}

func loadAccountKey(dir string) (ed25519.PrivateKey, ed25519.PublicKey, error) {
	seedPath := filepath.Join(dir, accountKeyFilename)
	var seed []byte
	if data, err := os.ReadFile(seedPath); err == nil {
		seed = data
	} else if !os.IsNotExist(err) {
		return nil, nil, fmt.Errorf("read account key: %w", err)
	}
	if len(seed) != ed25519.SeedSize {
		if seed == nil {
			seed = make([]byte, ed25519.SeedSize)
			if _, err := rand.Read(seed); err != nil {
				return nil, nil, fmt.Errorf("generate account key: %w", err)
			}
			if err := os.WriteFile(seedPath, seed, 0o600); err != nil {
				return nil, nil, fmt.Errorf("write account key: %w", err)
			}
			_ = os.Chmod(seedPath, 0o600)
		} else {
			return nil, nil, fmt.Errorf("account key %s must be a raw 32-byte ed25519 seed", seedPath)
		}
	}
	private := ed25519.NewKeyFromSeed(seed)
	public := append(ed25519.PublicKey(nil), private.Public().(ed25519.PublicKey)...)
	if err := os.WriteFile(
		filepath.Join(dir, accountPublicFilename),
		[]byte(base64.StdEncoding.EncodeToString(public)+"\n"),
		0o644,
	); err != nil {
		return nil, nil, fmt.Errorf("write account public key: %w", err)
	}
	return private, public, nil
}

func (s *accountService) saveLocked() error {
	if s.store == nil {
		return errNoStore
	}
	return s.store.saveAccount(&s.data)
}

func accountNow() int64 { return int64(time.Now().Unix()) }

func sha256Hex(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

func sha256HexString(value string) string { return sha256Hex([]byte(value)) }

func accountMaxBitrate(plan string) uint16 {
	if p, ok := accountPlans[plan]; ok {
		return p.maxBitrateMbps
	}
	return accountPlans["free"].maxBitrateMbps
}

func accountMaxDevices(plan string) int {
	if p, ok := accountPlans[plan]; ok {
		return p.maxDevices
	}
	return accountPlans["free"].maxDevices
}

// pbkdf2SHA256 implements PBKDF2-HMAC-SHA256 with the standard library so the
// relay binary keeps its zero-dependency build.
func pbkdf2SHA256(password, salt []byte, iterations, keyLen int) []byte {
	if iterations <= 0 || keyLen <= 0 {
		return nil
	}
	hashLen := sha256.Size
	blocks := (keyLen + hashLen - 1) / hashLen
	out := make([]byte, 0, blocks*hashLen)
	for block := 1; block <= blocks; block++ {
		mac := hmac.New(sha256.New, password)
		mac.Write(salt)
		var index [4]byte
		index[0] = byte(block >> 24)
		index[1] = byte(block >> 16)
		index[2] = byte(block >> 8)
		index[3] = byte(block)
		mac.Write(index[:])
		u := mac.Sum(nil)
		t := append([]byte(nil), u...)
		for i := 1; i < iterations; i++ {
			mac.Reset()
			mac.Write(u)
			u = mac.Sum(u[:0])
			for j := range t {
				t[j] ^= u[j]
			}
		}
		out = append(out, t...)
	}
	return out[:keyLen]
}

func (s *accountService) findUserByEmailLocked(email string) *accountUser {
	for _, user := range s.data.Users {
		if user.Email == email {
			return user
		}
	}
	return nil
}

func (s *accountService) countDevicesLocked(userID string) int {
	count := 0
	for _, device := range s.data.Devices {
		if device.UserID == userID {
			count++
		}
	}
	return count
}

func (s *accountService) issueSessionLocked(userID string) (string, error) {
	raw := make([]byte, 32)
	if _, err := rand.Read(raw); err != nil {
		return "", err
	}
	token := base64.RawURLEncoding.EncodeToString(raw)
	now := accountNow()
	s.data.Sessions[sha256HexString(token)] = &accountSession{
		UserID:    userID,
		CreatedAt: now,
		ExpiresAt: now + accountSessionTTL,
	}
	return token, nil
}

func (s *accountService) signup(email, password string) (accountUser, string, error) {
	email = strings.ToLower(strings.TrimSpace(email))
	if len(email) > accountMaxEmailLen || !accountEmailPattern.MatchString(email) {
		return accountUser{}, "", accountErr(400, "invalid_email", "邮箱格式不正确")
	}
	if runes := utf8.RuneCountInString(password); runes < accountMinPasswordLen || runes > accountMaxPasswordLen {
		return accountUser{}, "", accountErr(400, "weak_password", "密码至少 8 位")
	}
	salt := make([]byte, 16)
	if _, err := rand.Read(salt); err != nil {
		return accountUser{}, "", err
	}
	digest := pbkdf2SHA256([]byte(password), salt, s.iterations, 32)
	userID, err := randomHex(16)
	if err != nil {
		return accountUser{}, "", err
	}
	tenant := make([]byte, 16)
	if _, err := rand.Read(tenant); err != nil {
		return accountUser{}, "", err
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if s.findUserByEmailLocked(email) != nil {
		return accountUser{}, "", accountErr(409, "email_taken", "该邮箱已注册")
	}
	user := &accountUser{
		ID:                 userID,
		Email:              email,
		PasswordSalt:       salt,
		PasswordHash:       digest,
		PasswordIterations: s.iterations,
		TenantID:           tenant,
		Plan:               "free",
		CreatedAt:          accountNow(),
		Status:             "active",
	}
	s.data.Users[user.ID] = user
	token, err := s.issueSessionLocked(user.ID)
	if err != nil {
		delete(s.data.Users, user.ID)
		return accountUser{}, "", err
	}
	if err := s.saveLocked(); err != nil {
		delete(s.data.Users, user.ID)
		delete(s.data.Sessions, sha256HexString(token))
		return accountUser{}, "", err
	}
	return *user, token, nil
}

func (s *accountService) login(email, password string) (accountUser, string, error) {
	email = strings.ToLower(strings.TrimSpace(email))
	s.mu.Lock()
	stored := s.findUserByEmailLocked(email)
	var user accountUser
	if stored != nil {
		user = *stored
	}
	s.mu.Unlock()
	if stored == nil {
		// Keep the timing shape close to a real check. The HTTP handler
		// throttles repeated failures by email and source address; direct
		// service callers (tests) bypass that limiter.
		pbkdf2SHA256([]byte("xxxxxxxx"), make([]byte, 16), accountDefaultIterations, 32)
		return accountUser{}, "", accountErr(401, "bad_credentials", "邮箱或密码错误")
	}
	iterations := user.PasswordIterations
	if iterations <= 0 {
		iterations = accountDefaultIterations
	}
	digest := pbkdf2SHA256([]byte(password), user.PasswordSalt, iterations, 32)
	if subtle.ConstantTimeCompare(digest, user.PasswordHash) != 1 {
		return accountUser{}, "", accountErr(401, "bad_credentials", "邮箱或密码错误")
	}
	if user.Status != "active" {
		return accountUser{}, "", accountErr(403, "disabled", "账号已停用")
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	current, ok := s.data.Users[user.ID]
	if !ok || current.Status != "active" {
		return accountUser{}, "", accountErr(403, "disabled", "账号已停用")
	}
	token, err := s.issueSessionLocked(user.ID)
	if err != nil {
		return accountUser{}, "", err
	}
	if err := s.saveLocked(); err != nil {
		delete(s.data.Sessions, sha256HexString(token))
		return accountUser{}, "", err
	}
	return user, token, nil
}

func (s *accountService) userForToken(token string) (accountUser, bool) {
	if token == "" {
		return accountUser{}, false
	}
	now := accountNow()
	s.mu.Lock()
	defer s.mu.Unlock()
	session, ok := s.data.Sessions[sha256HexString(token)]
	if !ok || session.ExpiresAt <= now {
		return accountUser{}, false
	}
	user, ok := s.data.Users[session.UserID]
	if !ok || user.Status != "active" {
		return accountUser{}, false
	}
	return *user, true
}

func (s *accountService) logout(token string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	hash := sha256HexString(token)
	if _, ok := s.data.Sessions[hash]; !ok {
		return nil
	}
	delete(s.data.Sessions, hash)
	return s.saveLocked()
}

func (s *accountService) createEnrollment(userID, name string) (string, error) {
	raw := make([]byte, 6)
	if _, err := rand.Read(raw); err != nil {
		return "", err
	}
	code := fmt.Sprintf("%02X%02X-%02X%02X-%02X%02X", raw[0], raw[1], raw[2], raw[3], raw[4], raw[5])
	name = strings.TrimSpace(name)
	if name == "" {
		name = "未命名设备"
	}
	if runes := []rune(name); len(runes) > accountMaxNameLen {
		name = string(runes[:accountMaxNameLen])
	}
	now := accountNow()
	s.mu.Lock()
	defer s.mu.Unlock()
	s.data.Enrollments[sha256HexString(code)] = &accountEnrollment{
		UserID:    userID,
		Name:      name,
		CreatedAt: now,
		ExpiresAt: now + accountEnrollTTL,
	}
	if err := s.saveLocked(); err != nil {
		return "", err
	}
	return code, nil
}

func (s *accountService) newDeviceIDLocked() (string, error) {
	for i := 0; i < 100; i++ {
		raw := make([]byte, 4)
		if _, err := rand.Read(raw); err != nil {
			return "", err
		}
		value := (int(raw[0])<<24 | int(raw[1])<<16 | int(raw[2])<<8 | int(raw[3])) % 900_000_000
		id := fmt.Sprintf("%09d", 100_000_000+value)
		if _, exists := s.data.Devices[id]; !exists {
			return id, nil
		}
	}
	return "", accountErr(503, "id_space_exhausted", "设备 ID 空间已满")
}

type accountClaim struct {
	DeviceID     string `json:"device_id"`
	Cert         string `json:"cert"`
	RefreshToken string `json:"refresh_token"`
	UserID       string `json:"user_id"`
	TenantID     string `json:"tenant_id"`
	Plan         string `json:"plan"`
}

func (s *accountService) claim(code string, hostKey []byte, wantedID string) (accountClaim, error) {
	if len(hostKey) != identityKeySize {
		return accountClaim{}, accountErr(400, "bad_host_key", "主机公钥长度不正确")
	}
	normalized := strings.ToUpper(strings.TrimSpace(code))
	if normalized == "" {
		return accountClaim{}, accountErr(400, "bad_code", "注册码无效或已过期")
	}
	codeHash := sha256HexString(normalized)
	now := accountNow()

	s.mu.Lock()
	enrollment, ok := s.data.Enrollments[codeHash]
	if !ok || enrollment.Used || enrollment.ExpiresAt <= now {
		s.mu.Unlock()
		return accountClaim{}, accountErr(400, "bad_code", "注册码无效或已过期")
	}
	user, ok := s.data.Users[enrollment.UserID]
	if !ok {
		s.mu.Unlock()
		return accountClaim{}, accountErr(400, "bad_code", "注册码无效或已过期")
	}
	if user.Status != "active" {
		s.mu.Unlock()
		return accountClaim{}, accountErr(403, "disabled", "账号已停用")
	}
	if s.countDevicesLocked(user.ID) >= accountMaxDevices(user.Plan) {
		s.mu.Unlock()
		return accountClaim{}, accountErr(402, "device_limit", "当前套餐的设备数已用完")
	}
	deviceID := ""
	if validID(wantedID) {
		if _, taken := s.data.Devices[wantedID]; !taken {
			deviceID = wantedID
		}
	}
	if deviceID == "" {
		var err error
		deviceID, err = s.newDeviceIDLocked()
		if err != nil {
			s.mu.Unlock()
			return accountClaim{}, err
		}
	}
	refreshRaw := make([]byte, 32)
	if _, err := rand.Read(refreshRaw); err != nil {
		s.mu.Unlock()
		return accountClaim{}, err
	}
	refresh := base64.RawURLEncoding.EncodeToString(refreshRaw)
	s.data.Devices[deviceID] = &accountDevice{
		DeviceID:    deviceID,
		HostKey:     append([]byte(nil), hostKey...),
		UserID:      user.ID,
		Name:        enrollment.Name,
		RefreshHash: sha256HexString(refresh),
		CreatedAt:   now,
		LastSeen:    now,
	}
	enrollment.Used = true
	if err := s.saveLocked(); err != nil {
		delete(s.data.Devices, deviceID)
		enrollment.Used = false
		s.mu.Unlock()
		return accountClaim{}, err
	}
	tenant := append([]byte(nil), user.TenantID...)
	plan := user.Plan
	userID := user.ID
	s.mu.Unlock()

	cert := s.makeDeviceCert(deviceID, hostKey, tenant, accountMaxBitrate(plan))
	return accountClaim{
		DeviceID:     deviceID,
		Cert:         base64.StdEncoding.EncodeToString(cert),
		RefreshToken: refresh,
		UserID:       userID,
		TenantID:     base64.StdEncoding.EncodeToString(tenant),
		Plan:         plan,
	}, nil
}

func (s *accountService) refreshCert(deviceID, refresh string, hostKey []byte) (map[string]any, error) {
	s.mu.Lock()
	device, ok := s.data.Devices[deviceID]
	if !ok || device.RefreshHash != sha256HexString(refresh) || len(hostKey) != len(device.HostKey) ||
		subtle.ConstantTimeCompare(hostKey, device.HostKey) != 1 {
		s.mu.Unlock()
		return nil, accountErr(401, "bad_device_credential", "设备凭据无效")
	}
	user, ok := s.data.Users[device.UserID]
	if !ok {
		s.mu.Unlock()
		return nil, accountErr(401, "bad_device_credential", "设备凭据无效")
	}
	if user.Status != "active" {
		s.mu.Unlock()
		return nil, accountErr(403, "disabled", "账号已停用")
	}
	device.LastSeen = accountNow()
	tenant := append([]byte(nil), user.TenantID...)
	plan := user.Plan
	if err := s.saveLocked(); err != nil {
		s.mu.Unlock()
		return nil, err
	}
	s.mu.Unlock()
	cert := s.makeDeviceCert(deviceID, hostKey, tenant, accountMaxBitrate(plan))
	return map[string]any{
		"device_id": deviceID,
		"cert":      base64.StdEncoding.EncodeToString(cert),
		"plan":      plan,
	}, nil
}

type accountDeviceView struct {
	DeviceID   string `json:"device_id"`
	Name       string `json:"name"`
	Owner      bool   `json:"owner"`
	Permission string `json:"permission"`
	Plan       string `json:"plan,omitempty"`
}

func shareKey(deviceID, userID string) string { return deviceID + "/" + userID }

// ticketUserKey is the truncated SHA-256 of the account id that makeTicket
// writes into the wire format. Revocation cutoffs use the same 16-byte key so
// the relay can match a ticket without knowing the account table.
func ticketUserKey(userID string) string {
	digest := sha256.Sum256([]byte(userID))
	return hex.EncodeToString(digest[:16])
}

func revokedBeforeCutoff(cutoffs map[string]int64, key string, issuedAt uint64) bool {
	cutoff, ok := cutoffs[key]
	return ok && issuedAt < uint64(cutoff)
}

// revokedCert reports whether a device certificate was invalidated by deleting
// the device or by disabling the account that owns its tenant. The relay calls
// this after signature and expiry checks; an external account issuer has no
// local store, so revocation only applies to the built-in control plane.
func (s *accountService) revokedCert(deviceID string, tenant []byte, issuedAt uint64) bool {
	if deviceID == "" {
		return true
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return revokedBeforeCutoff(s.data.RevokedDevices, deviceID, issuedAt) ||
		revokedBeforeCutoff(s.data.RevokedTenants, hex.EncodeToString(tenant), issuedAt)
}

func (s *accountService) revokedTicket(deviceID string, userID, tenant []byte, issuedAt uint64) bool {
	if deviceID == "" {
		return true
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return revokedBeforeCutoff(s.data.RevokedDevices, deviceID, issuedAt) ||
		revokedBeforeCutoff(s.data.RevokedUsers, hex.EncodeToString(userID), issuedAt) ||
		revokedBeforeCutoff(s.data.RevokedTenants, hex.EncodeToString(tenant), issuedAt)
}

func (s *accountService) devicesFor(userID string) []accountDeviceView {
	s.mu.Lock()
	defer s.mu.Unlock()
	user, ok := s.data.Users[userID]
	if !ok {
		return nil
	}
	out := make([]accountDeviceView, 0)
	for _, device := range s.data.Devices {
		if device.UserID == userID {
			out = append(out, accountDeviceView{
				DeviceID:   device.DeviceID,
				Name:       device.Name,
				Owner:      true,
				Permission: "control",
				Plan:       user.Plan,
			})
			continue
		}
		if permission, shared := s.data.Shares[shareKey(device.DeviceID, userID)]; shared {
			out = append(out, accountDeviceView{
				DeviceID:   device.DeviceID,
				Name:       device.Name,
				Owner:      false,
				Permission: permission,
			})
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].DeviceID < out[j].DeviceID })
	return out
}

func (s *accountService) ticketFor(userID, deviceID string) (map[string]any, error) {
	s.mu.Lock()
	device, ok := s.data.Devices[deviceID]
	if !ok {
		s.mu.Unlock()
		return nil, accountErr(404, "not_found", "设备不存在")
	}
	_, shared := s.data.Shares[shareKey(deviceID, userID)]
	if device.UserID != userID && !shared {
		s.mu.Unlock()
		return nil, accountErr(403, "forbidden", "没有该设备的访问权限")
	}
	owner, ok := s.data.Users[device.UserID]
	if !ok {
		s.mu.Unlock()
		return nil, accountErr(404, "not_found", "设备不存在")
	}
	if owner.Status != "active" {
		s.mu.Unlock()
		return nil, accountErr(403, "disabled", "设备所属账号已停用")
	}
	tenant := append([]byte(nil), owner.TenantID...)
	bitrate := accountMaxBitrate(owner.Plan)
	s.mu.Unlock()

	expires := accountNow() + s.ticketTTL
	ticket := s.makeTicket(deviceID, userID, tenant, bitrate, expires)
	return map[string]any{
		"device_id":  deviceID,
		"ticket":     base64.StdEncoding.EncodeToString(ticket),
		"expires_at": expires,
	}, nil
}

func (s *accountService) share(ownerID, deviceID, email, permission string) error {
	if permission != "view" && permission != "control" {
		return accountErr(400, "bad_permission", "权限只能是 view 或 control")
	}
	email = strings.ToLower(strings.TrimSpace(email))
	s.mu.Lock()
	defer s.mu.Unlock()
	device, ok := s.data.Devices[deviceID]
	if !ok || device.UserID != ownerID {
		return accountErr(404, "not_found", "设备不存在")
	}
	grantee := s.findUserByEmailLocked(email)
	if grantee == nil {
		return accountErr(404, "no_such_user", "该邮箱尚未注册")
	}
	if grantee.ID == ownerID {
		return accountErr(400, "self_share", "不能共享给自己")
	}
	s.data.Shares[shareKey(deviceID, grantee.ID)] = permission
	return s.saveLocked()
}

func (s *accountService) setPlan(userID, plan string) error {
	if _, ok := accountPlans[plan]; !ok {
		return accountErr(400, "bad_plan", "未知套餐")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	user, ok := s.data.Users[userID]
	if !ok {
		return accountErr(404, "not_found", "账号不存在")
	}
	user.Plan = plan
	return s.saveLocked()
}

func (s *accountService) setStatus(userID, status string) error {
	if status != "active" && status != "disabled" {
		return accountErr(400, "bad_status", "状态只能是 active 或 disabled")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	user, ok := s.data.Users[userID]
	if !ok {
		return accountErr(404, "not_found", "账号不存在")
	}
	user.Status = status
	if status != "active" {
		// The +1 covers credentials issued in the same second as the change;
		// timestamps on the wire have one-second resolution. New credentials
		// issued after the cutoff second keep working, so re-enabling does not
		// resurrect the old ones but does allow fresh ones.
		cutoff := accountNow() + 1
		// The tenant cutoff covers the account's own devices and tickets for
		// them (including shared access); the user cutoff covers tickets
		// issued to this user on somebody else's device.
		s.data.RevokedTenants[hex.EncodeToString(user.TenantID)] = cutoff
		s.data.RevokedUsers[ticketUserKey(userID)] = cutoff
		for hash, session := range s.data.Sessions {
			if session.UserID == userID {
				delete(s.data.Sessions, hash)
			}
		}
	}
	return s.saveLocked()
}

func (s *accountService) deleteDevice(deviceID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.data.Devices[deviceID]; !ok {
		return accountErr(404, "not_found", "设备不存在")
	}
	s.data.RevokedDevices[deviceID] = accountNow() + 1
	delete(s.data.Devices, deviceID)
	prefix := deviceID + "/"
	for key := range s.data.Shares {
		if strings.HasPrefix(key, prefix) {
			delete(s.data.Shares, key)
		}
	}
	return s.saveLocked()
}

type accountAdminSnapshot struct {
	Users   []map[string]any `json:"users"`
	Devices []map[string]any `json:"devices"`
}

func (s *accountService) adminSnapshot() accountAdminSnapshot {
	s.mu.Lock()
	defer s.mu.Unlock()
	users := make([]map[string]any, 0, len(s.data.Users))
	for _, user := range s.data.Users {
		users = append(users, map[string]any{
			"id":         user.ID,
			"email":      user.Email,
			"plan":       user.Plan,
			"status":     user.Status,
			"created_at": user.CreatedAt,
			"tenant_id":  base64.StdEncoding.EncodeToString(user.TenantID),
		})
	}
	devices := make([]map[string]any, 0, len(s.data.Devices))
	for _, device := range s.data.Devices {
		devices = append(devices, map[string]any{
			"device_id":  device.DeviceID,
			"user_id":    device.UserID,
			"name":       device.Name,
			"created_at": device.CreatedAt,
			"last_seen":  device.LastSeen,
		})
	}
	sortAccountRows(users, "created_at")
	sortAccountRows(devices, "created_at")
	return accountAdminSnapshot{Users: users, Devices: devices}
}

func sortAccountRows(rows []map[string]any, key string) {
	// Insertion sort keeps this dependency-free; account tables are small.
	for i := 1; i < len(rows); i++ {
		for j := i; j > 0; j-- {
			left, _ := rows[j-1][key].(int64)
			right, _ := rows[j][key].(int64)
			if left <= right {
				break
			}
			rows[j-1], rows[j] = rows[j], rows[j-1]
		}
	}
}

func (s *accountService) stats() map[string]int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return map[string]int{
		"users":   len(s.data.Users),
		"devices": len(s.data.Devices),
		"shares":  len(s.data.Shares),
	}
}

func (s *accountService) makeDeviceCert(deviceID string, hostKey, tenant []byte, maxBitrate uint16) []byte {
	issued := accountNow()
	out := make([]byte, deviceCertSize)
	out[0] = deviceCertType
	copy(out[1:1+idSize], deviceID)
	copy(out[1+idSize:1+idSize+identityKeySize], hostKey)
	off := 1 + idSize + identityKeySize
	copy(out[off:off+16], tenant)
	off += 16
	putLe64(out[off:], uint64(issued))
	putLe64(out[off+8:], uint64(issued+accountDeviceCertTTL))
	putLe16(out[off+16:], maxBitrate)
	sig := ed25519.Sign(s.private, out[:deviceCertSignedSize])
	copy(out[deviceCertSignedSize:], sig)
	return out
}

func (s *accountService) makeTicket(deviceID, userID string, tenant []byte, maxBitrate uint16, expires int64) []byte {
	issued := accountNow()
	out := make([]byte, sessionTicketSize)
	out[0] = sessionTicketType
	copy(out[1:1+idSize], deviceID)
	uid := sha256.Sum256([]byte(userID))
	copy(out[1+idSize:1+idSize+16], uid[:16])
	copy(out[1+idSize+16:1+idSize+32], tenant)
	off := 1 + idSize + 32
	putLe64(out[off:], uint64(issued))
	putLe64(out[off+8:], uint64(expires))
	putLe16(out[off+16:], maxBitrate)
	putLe32(out[off+18:], 0)
	jti := make([]byte, 16)
	if _, err := rand.Read(jti); err != nil {
		log.Printf("account: cannot generate ticket id: %v", err)
	}
	copy(out[off+22:off+38], jti)
	sig := ed25519.Sign(s.private, out[:sessionTicketSignedSize])
	copy(out[sessionTicketSignedSize:], sig)
	return out
}

func randomHex(bytesLen int) (string, error) {
	raw := make([]byte, bytesLen)
	if _, err := rand.Read(raw); err != nil {
		return "", err
	}
	return hex.EncodeToString(raw), nil
}

func validAccountUserID(id string) bool { return accountUserIDPattern.MatchString(id) }

func publicAccountUser(user accountUser) map[string]any {
	return map[string]any{
		"id":               user.ID,
		"email":            user.Email,
		"plan":             user.Plan,
		"tenant_id":        base64.StdEncoding.EncodeToString(user.TenantID),
		"max_devices":      accountMaxDevices(user.Plan),
		"max_bitrate_mbps": accountMaxBitrate(user.Plan),
	}
}

func bearerToken(r *http.Request) string {
	header := r.Header.Get("Authorization")
	if !strings.HasPrefix(header, "Bearer ") {
		return ""
	}
	return strings.TrimSpace(strings.TrimPrefix(header, "Bearer "))
}

func readAccountJSON(r *http.Request) (map[string]any, error) {
	if r.ContentLength > accountMaxBody {
		return nil, accountErr(400, "bad_request", "请求体过大或为空")
	}
	body, err := io.ReadAll(io.LimitReader(r.Body, accountMaxBody+1))
	if err != nil {
		return nil, accountErr(400, "bad_request", "请求体过大或为空")
	}
	if len(body) == 0 || len(body) > accountMaxBody {
		return nil, accountErr(400, "bad_request", "请求体过大或为空")
	}
	var value map[string]any
	if err := json.Unmarshal(body, &value); err != nil || value == nil {
		return nil, accountErr(400, "bad_json", "请求体不是 JSON")
	}
	return value, nil
}

func jsonString(body map[string]any, key string) string {
	value, _ := body[key].(string)
	return value
}

func (m *master) writeAccountError(w http.ResponseWriter, err error) {
	var api *accountError
	if errors.As(err, &api) {
		writeJSON(w, api.status, map[string]string{"error": api.code, "message": api.message})
		return
	}
	log.Printf("account request failed: %v", err)
	writeJSON(w, http.StatusInternalServerError, map[string]string{"error": "internal", "message": "服务器内部错误"})
}

func (m *master) requireAccountUser(w http.ResponseWriter, r *http.Request) (accountUser, bool) {
	user, ok := m.account.userForToken(bearerToken(r))
	if !ok {
		m.writeAccountError(w, accountErr(401, "unauthorized", "请先登录"))
		return accountUser{}, false
	}
	return user, true
}

func (m *master) requireAccountAdmin(w http.ResponseWriter, r *http.Request) bool {
	if !m.adminAllowed(r) {
		m.writeAccountError(w, accountErr(403, "forbidden", "管理员密钥无效"))
		return false
	}
	return true
}

// handleAccount routes the built-in account control plane. The same admin HTTP
// listener serves it, so clients use the admin address (usually behind an
// HTTPS reverse proxy) as their account server.
func (m *master) handleAccount(w http.ResponseWriter, r *http.Request) {
	if m.account == nil {
		http.NotFound(w, r)
		return
	}
	path := r.URL.Path
	switch {
	case path == "/healthz":
		if r.Method != http.MethodGet {
			m.methodNotAllowed(w)
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "time": accountNow()})
		return
	case path == "/v1/signup":
		if r.Method != http.MethodPost {
			m.methodNotAllowed(w)
			return
		}
		body, err := readAccountJSON(r)
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		user, token, err := m.account.signup(jsonString(body, "email"), jsonString(body, "password"))
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		m.audit.record(auditEvent{Kind: "signup", Actor: user.Email, Detail: "account created",
			Remote: requestHost(r)})
		writeJSON(w, http.StatusCreated, map[string]any{"token": token, "user": publicAccountUser(user)})
		return
	case path == "/v1/login":
		if r.Method != http.MethodPost {
			m.methodNotAllowed(w)
			return
		}
		body, err := readAccountJSON(r)
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		email := strings.ToLower(strings.TrimSpace(jsonString(body, "email")))
		remote := requestHost(r)
		now := time.Now()
		if wait := m.logins.retryAfter(email, remote, now); wait > 0 {
			w.Header().Set("Retry-After", retryAfterHeader(wait))
			m.audit.add(auditEvent{Kind: "login_blocked", Actor: email, Detail: "attempt while blocked",
				Remote: remote})
			m.writeAccountError(w, accountErr(429, "rate_limited", "尝试过于频繁，请稍后再试"))
			return
		}
		user, token, err := m.account.login(email, jsonString(body, "password"))
		if err != nil {
			var api *accountError
			badPassword := errors.As(err, &api) && api.status == http.StatusUnauthorized
			detail := "rejected"
			if api != nil {
				detail = api.code
			}
			if badPassword {
				if wait := m.logins.failure(email, remote, now); wait > 0 {
					w.Header().Set("Retry-After", retryAfterHeader(wait))
					m.audit.record(auditEvent{Kind: "login_blocked", Actor: email, Detail: "too many failures",
						Remote: remote})
					m.writeAccountError(w, accountErr(429, "rate_limited", "尝试过于频繁，请稍后再试"))
					return
				}
			}
			m.audit.add(auditEvent{Kind: "login_fail", Actor: email, Detail: detail, Remote: remote})
			m.writeAccountError(w, err)
			return
		}
		m.logins.success(email)
		m.audit.record(auditEvent{Kind: "login_ok", Actor: user.Email, Detail: "session issued", Remote: remote})
		writeJSON(w, http.StatusOK, map[string]any{"token": token, "user": publicAccountUser(user)})
		return
	case path == "/v1/logout":
		if r.Method != http.MethodPost {
			m.methodNotAllowed(w)
			return
		}
		if err := m.account.logout(bearerToken(r)); err != nil {
			m.writeAccountError(w, err)
			return
		}
		writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
		return
	case path == "/v1/me":
		if r.Method != http.MethodGet {
			m.methodNotAllowed(w)
			return
		}
		user, ok := m.requireAccountUser(w, r)
		if !ok {
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"user": publicAccountUser(user)})
		return
	case path == "/v1/enrollments":
		if r.Method != http.MethodPost {
			m.methodNotAllowed(w)
			return
		}
		user, ok := m.requireAccountUser(w, r)
		if !ok {
			return
		}
		body, err := readAccountJSON(r)
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		code, err := m.account.createEnrollment(user.ID, jsonString(body, "name"))
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		writeJSON(w, http.StatusCreated, map[string]any{"code": code, "expires_in": accountEnrollTTL})
		return
	case path == "/v1/claim":
		if r.Method != http.MethodPost {
			m.methodNotAllowed(w)
			return
		}
		body, err := readAccountJSON(r)
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		hostKey, err := base64.StdEncoding.DecodeString(jsonString(body, "host_key"))
		if err != nil {
			m.writeAccountError(w, accountErr(400, "bad_host_key", "主机公钥不是 base64"))
			return
		}
		claim, err := m.account.claim(jsonString(body, "code"), hostKey, jsonString(body, "device_id"))
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		writeJSON(w, http.StatusCreated, claim)
		return
	case path == "/v1/devices/refresh":
		if r.Method != http.MethodPost {
			m.methodNotAllowed(w)
			return
		}
		body, err := readAccountJSON(r)
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		hostKey, err := base64.StdEncoding.DecodeString(jsonString(body, "host_key"))
		if err != nil {
			m.writeAccountError(w, accountErr(400, "bad_host_key", "主机公钥不是 base64"))
			return
		}
		result, err := m.account.refreshCert(
			jsonString(body, "device_id"), jsonString(body, "refresh_token"), hostKey)
		if err != nil {
			m.writeAccountError(w, err)
			return
		}
		writeJSON(w, http.StatusOK, result)
		return
	case path == "/v1/devices" || path == "/v1/addressbook":
		if r.Method != http.MethodGet {
			m.methodNotAllowed(w)
			return
		}
		user, ok := m.requireAccountUser(w, r)
		if !ok {
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"devices": m.account.devicesFor(user.ID)})
		return
	case path == "/v1/admin/users":
		if r.Method != http.MethodGet {
			m.methodNotAllowed(w)
			return
		}
		if !m.requireAccountAdmin(w, r) {
			return
		}
		writeJSON(w, http.StatusOK, m.account.adminSnapshot())
		return
	case path == "/v1/admin/stats":
		if r.Method != http.MethodGet {
			m.methodNotAllowed(w)
			return
		}
		if !m.requireAccountAdmin(w, r) {
			return
		}
		writeJSON(w, http.StatusOK, m.account.stats())
		return
	}

	if strings.HasPrefix(path, "/v1/devices/") {
		parts := strings.Split(strings.TrimPrefix(path, "/v1/devices/"), "/")
		if len(parts) == 2 && validID(parts[0]) {
			switch parts[1] {
			case "ticket":
				if r.Method != http.MethodPost {
					m.methodNotAllowed(w)
					return
				}
				user, ok := m.requireAccountUser(w, r)
				if !ok {
					return
				}
				result, err := m.account.ticketFor(user.ID, parts[0])
				if err != nil {
					m.writeAccountError(w, err)
					return
				}
				writeJSON(w, http.StatusOK, result)
				return
			case "share":
				if r.Method != http.MethodPost {
					m.methodNotAllowed(w)
					return
				}
				user, ok := m.requireAccountUser(w, r)
				if !ok {
					return
				}
				body, err := readAccountJSON(r)
				if err != nil {
					m.writeAccountError(w, err)
					return
				}
				permission := jsonString(body, "permission")
				if permission == "" {
					permission = "control"
				}
				if err := m.account.share(user.ID, parts[0], jsonString(body, "email"), permission); err != nil {
					m.writeAccountError(w, err)
					return
				}
				writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
				return
			}
		}
	}

	if strings.HasPrefix(path, "/v1/admin/users/") {
		parts := strings.Split(strings.TrimPrefix(path, "/v1/admin/users/"), "/")
		if len(parts) == 2 && validAccountUserID(parts[0]) && r.Method == http.MethodPost {
			if !m.requireAccountAdmin(w, r) {
				return
			}
			body, err := readAccountJSON(r)
			if err != nil {
				m.writeAccountError(w, err)
				return
			}
			detail := ""
			switch parts[1] {
			case "plan":
				plan := jsonString(body, "plan")
				err = m.account.setPlan(parts[0], plan)
				detail = "plan " + parts[0] + "=" + plan
			case "status":
				status := jsonString(body, "status")
				err = m.account.setStatus(parts[0], status)
				detail = "status " + parts[0] + "=" + status
			default:
				http.NotFound(w, r)
				return
			}
			if err != nil {
				m.writeAccountError(w, err)
				return
			}
			m.audit.record(auditEvent{Kind: "admin", Actor: "admin", Detail: detail, Remote: requestHost(r)})
			writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
			return
		}
	}

	if strings.HasPrefix(path, "/v1/admin/devices/") {
		deviceID := strings.TrimPrefix(path, "/v1/admin/devices/")
		if r.Method == http.MethodDelete && validID(deviceID) {
			if !m.requireAccountAdmin(w, r) {
				return
			}
			if err := m.account.deleteDevice(deviceID); err != nil {
				m.writeAccountError(w, err)
				return
			}
			m.audit.record(auditEvent{Kind: "admin", Actor: "admin", Detail: "delete-device " + deviceID,
				Remote: requestHost(r)})
			writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
			return
		}
	}

	http.NotFound(w, r)
}

func (m *master) methodNotAllowed(w http.ResponseWriter) {
	writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "method_not_allowed", "message": "请求方法不支持"})
}
