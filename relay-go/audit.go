package main

// Security audit trail and login throttling for the admin HTTP listener.
//
// Events are appended to the master SQLite database (store.go) and the newest
// auditMaxEvents rows are kept so the table cannot grow without bound. Login
// throttling stays in memory: it only mirrors recent failures and needs no
// durability across a restart. Security-relevant transitions (successful
// logins, blocks, admin mutations) also go to stderr so they survive even if
// the database becomes unavailable.

import (
	"log"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	auditMaxEvents    = 2048
	auditMaxActorLen  = 96
	auditMaxDetailLen = 160

	// Wrong passwords for one email are cheap to replay. Five failures in
	// fifteen minutes lock the address for five minutes; a valid login clears
	// the counter. The per-IP limit is deliberately looser so a shared NAT or
	// reverse proxy does not take an office offline from a few typos.
	loginEmailMaxFailures = 5
	loginEmailWindow      = 15 * time.Minute
	loginEmailBlock       = 5 * time.Minute
	loginIPMaxFailures    = 40
	loginIPWindow         = 10 * time.Minute
	loginIPBlock          = 5 * time.Minute
	loginMaxEntries       = 4096
)

type auditEvent struct {
	Time   int64  `json:"time"`
	Kind   string `json:"kind"`
	Actor  string `json:"actor"`
	Detail string `json:"detail"`
	Remote string `json:"remote"`
}

type auditLog struct {
	// store is nil when persistence is disabled (for example in unit tests
	// that never touch the admin listener). Events are then dropped and
	// recent() returns nothing.
	store *store
	mu    sync.Mutex
	count int
}

// useStore attaches the database and sizes the in-memory counter from it.
func (a *auditLog) useStore(st *store) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.store = st
	a.count = 0
	if st == nil {
		return
	}
	count, err := st.auditCount()
	if err != nil {
		log.Printf("cannot count audit events: %v", err)
		return
	}
	a.count = count
}

// add stores one event without touching the process log. Use it for events an
// unauthenticated caller can generate at will (failed logins); record() is for
// the low-volume events that belong in the durable log.
func (a *auditLog) add(e auditEvent) {
	e.Time = time.Now().Unix()
	e.Actor = cleanAuditText(e.Actor, auditMaxActorLen)
	e.Detail = cleanAuditText(e.Detail, auditMaxDetailLen)
	e.Remote = cleanAuditText(e.Remote, auditMaxActorLen)
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.store == nil {
		return
	}
	if err := a.store.addAudit(e); err != nil {
		log.Printf("cannot write audit event: %v", err)
		return
	}
	a.count++
	if a.count <= auditMaxEvents {
		return
	}
	if err := a.store.pruneAudit(auditMaxEvents); err != nil {
		log.Printf("cannot prune audit events: %v", err)
		return
	}
	a.count = auditMaxEvents
}

func (a *auditLog) record(e auditEvent) {
	a.add(e)
	log.Printf("audit: %s actor=%q detail=%q remote=%s", e.Kind, cleanAuditText(e.Actor, auditMaxActorLen),
		cleanAuditText(e.Detail, auditMaxDetailLen), cleanAuditText(e.Remote, auditMaxActorLen))
}

// recent returns the newest `limit` events, newest first.
func (a *auditLog) recent(limit int) []auditEvent {
	a.mu.Lock()
	st := a.store
	a.mu.Unlock()
	if st == nil {
		return nil
	}
	out, err := st.recentAudit(limit)
	if err != nil {
		log.Printf("cannot read audit events: %v", err)
		return nil
	}
	return out
}

// cleanAuditText strips control characters (log injection) and caps the length
// by rune count so one hostile email cannot fill the ring.
func cleanAuditText(s string, limit int) string {
	s = strings.Map(func(r rune) rune {
		if r < 0x20 || r == 0x7f {
			return -1
		}
		return r
	}, s)
	runes := []rune(strings.TrimSpace(s))
	if len(runes) > limit {
		runes = runes[:limit]
	}
	return string(runes)
}

type loginAttempt struct {
	failures     int
	windowStart  time.Time
	blockedUntil time.Time
	lastSeen     time.Time
}

// loginLimiter throttles account login attempts by email and by client host.
// The zero value is ready to use; the maps are created on the first failure.
type loginLimiter struct {
	mu      sync.Mutex
	byEmail map[string]*loginAttempt
	byIP    map[string]*loginAttempt
}

// normalizeLoginKey applies the same normalization to every attempt for a
// key: case and surrounding space must not open a fresh bucket, and a hostile
// multi-kilobyte email must not become a multi-kilobyte map key.
func normalizeLoginKey(key string) string {
	key = strings.ToLower(strings.TrimSpace(key))
	if len(key) > accountMaxEmailLen {
		key = key[:accountMaxEmailLen]
	}
	return key
}

// retryAfter reports how long the caller must wait before another attempt.
func (l *loginLimiter) retryAfter(email, ip string, now time.Time) time.Duration {
	email = normalizeLoginKey(email)
	l.mu.Lock()
	defer l.mu.Unlock()
	emailWait := blockedFor(l.byEmail, email, now)
	ipWait := blockedFor(l.byIP, ip, now)
	if ipWait > emailWait {
		return ipWait
	}
	return emailWait
}

func blockedFor(attempts map[string]*loginAttempt, key string, now time.Time) time.Duration {
	if key == "" || attempts == nil {
		return 0
	}
	if a := attempts[key]; a != nil && now.Before(a.blockedUntil) {
		return a.blockedUntil.Sub(now)
	}
	return 0
}

// failure records a wrong password (or an unknown email) and returns the block
// duration when this attempt crossed a threshold.
func (l *loginLimiter) failure(email, ip string, now time.Time) time.Duration {
	email = normalizeLoginKey(email)
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.byEmail == nil {
		l.byEmail = make(map[string]*loginAttempt)
	}
	if l.byIP == nil {
		l.byIP = make(map[string]*loginAttempt)
	}
	emailWait := bumpAttempts(l.byEmail, email, loginEmailMaxFailures, loginEmailWindow, loginEmailBlock, now)
	ipWait := bumpAttempts(l.byIP, ip, loginIPMaxFailures, loginIPWindow, loginIPBlock, now)
	if ipWait > emailWait {
		return ipWait
	}
	return emailWait
}

// success clears the email counter: the password was right, so earlier typos
// are no longer evidence of guessing. The IP counter is kept, otherwise one
// valid account could reset a shared address bucket.
func (l *loginLimiter) success(email string) {
	email = normalizeLoginKey(email)
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.byEmail, email)
}

func bumpAttempts(attempts map[string]*loginAttempt, key string, max int, window, block time.Duration,
	now time.Time) time.Duration {
	if key == "" {
		return 0
	}
	a, ok := attempts[key]
	if !ok {
		if len(attempts) >= loginMaxEntries {
			trimAttempts(attempts, now, window)
		}
		a = &loginAttempt{windowStart: now}
		attempts[key] = a
	} else if now.Sub(a.windowStart) > window {
		a.failures = 0
		a.windowStart = now
		a.blockedUntil = time.Time{}
	}
	a.failures++
	a.lastSeen = now
	if a.failures < max {
		return 0
	}
	a.failures = 0
	a.windowStart = now
	a.blockedUntil = now.Add(block)
	return block
}

// trimAttempts keeps the table bounded when it is full: first drop entries that
// are neither blocked nor inside their counting window, then evict the least
// recently seen rows. Attacker-chosen emails and source addresses therefore
// cannot grow the limiter without limit.
func trimAttempts(attempts map[string]*loginAttempt, now time.Time, window time.Duration) {
	for key, a := range attempts {
		if now.After(a.blockedUntil) && now.Sub(a.windowStart) > window {
			delete(attempts, key)
		}
	}
	for len(attempts) >= loginMaxEntries {
		var oldestKey string
		var oldest time.Time
		for key, a := range attempts {
			if oldestKey == "" || a.lastSeen.Before(oldest) {
				oldestKey, oldest = key, a.lastSeen
			}
		}
		if oldestKey == "" {
			return
		}
		delete(attempts, oldestKey)
	}
}

func retryAfterHeader(d time.Duration) string {
	seconds := int64((d + time.Second - 1) / time.Second)
	if seconds < 1 {
		seconds = 1
	}
	return strconv.FormatInt(seconds, 10)
}

// requestHost is the audit identity of an HTTP caller. X-Forwarded-For is
// deliberately ignored: without a trusted-proxy configuration it is just a
// client-supplied string.
func requestHost(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		host = r.RemoteAddr
	}
	return host
}
