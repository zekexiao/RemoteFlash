package main

import (
	"fmt"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestLoginLimiterEmailBlock(t *testing.T) {
	var l loginLimiter
	now := time.Unix(1_700_000_000, 0)
	const email = "user@example.com"
	const ip = "192.0.2.10"
	if wait := l.retryAfter(email, ip, now); wait != 0 {
		t.Fatalf("fresh limiter already blocks: %v", wait)
	}
	for i := 0; i < loginEmailMaxFailures-1; i++ {
		if wait := l.failure(email, ip, now); wait != 0 {
			t.Fatalf("failure %d blocked early: %v", i, wait)
		}
	}
	if wait := l.failure(email, ip, now); wait != loginEmailBlock {
		t.Fatalf("threshold block = %v, want %v", wait, loginEmailBlock)
	}
	if wait := l.retryAfter(email, "198.51.100.7", now.Add(time.Minute)); wait != loginEmailBlock-time.Minute {
		t.Fatalf("blocked email retry = %v", wait)
	}
	// One locked email must not lock unrelated accounts behind the same NAT.
	if wait := l.retryAfter("other@example.com", ip, now); wait != 0 {
		t.Fatalf("other email blocked: %v", wait)
	}
	if wait := l.retryAfter(email, ip, now.Add(loginEmailBlock+time.Second)); wait != 0 {
		t.Fatalf("block did not expire: %v", wait)
	}
}

func TestLoginLimiterSuccessResets(t *testing.T) {
	var l loginLimiter
	now := time.Unix(1_700_000_000, 0)
	const email = "user@example.com"
	const ip = "192.0.2.10"
	for i := 0; i < loginEmailMaxFailures-1; i++ {
		l.failure(email, ip, now)
	}
	l.success(email)
	for i := 0; i < loginEmailMaxFailures-1; i++ {
		if wait := l.failure(email, ip, now); wait != 0 {
			t.Fatalf("success did not reset the counter: %v", wait)
		}
	}
}

func TestLoginLimiterIPBlock(t *testing.T) {
	var l loginLimiter
	now := time.Unix(1_700_000_000, 0)
	const ip = "203.0.113.7"
	var wait time.Duration
	for i := 0; i < loginIPMaxFailures; i++ {
		wait = l.failure(fmt.Sprintf("user%d@example.com", i), ip, now)
	}
	if wait != loginIPBlock {
		t.Fatalf("ip threshold block = %v, want %v", wait, loginIPBlock)
	}
	if got := l.retryAfter("fresh@example.com", ip, now); got != loginIPBlock {
		t.Fatalf("blocked ip retry = %v", got)
	}
}

func TestLoginLimiterKeyNormalization(t *testing.T) {
	var l loginLimiter
	now := time.Unix(1_700_000_000, 0)
	for i := 0; i < loginEmailMaxFailures; i++ {
		l.failure(" User@Example.com ", "192.0.2.10", now)
	}
	if wait := l.retryAfter("user@example.com", "192.0.2.10", now); wait != loginEmailBlock {
		t.Fatalf("case/space variants did not share the bucket: %v", wait)
	}

	// A hostile multi-kilobyte email collapses to one capped key instead of
	// becoming a map entry per request.
	var huge loginLimiter
	key := strings.Repeat("z", 10000)
	huge.failure(key+"a", "192.0.2.11", now)
	huge.failure(key+"b", "192.0.2.11", now)
	huge.mu.Lock()
	entries := len(huge.byEmail)
	huge.mu.Unlock()
	if entries != 1 {
		t.Fatalf("long emails created %d entries, want 1", entries)
	}
}

func TestLoginLimiterBounded(t *testing.T) {
	var l loginLimiter
	now := time.Unix(1_700_000_000, 0)
	for i := 0; i < loginMaxEntries+200; i++ {
		l.failure(fmt.Sprintf("user%d@example.com", i), fmt.Sprintf("198.51.100.%d", i%250), now)
	}
	l.mu.Lock()
	emails, ips := len(l.byEmail), len(l.byIP)
	l.mu.Unlock()
	if emails > loginMaxEntries || ips > loginMaxEntries {
		t.Fatalf("limiter grew unbounded: %d emails, %d ips", emails, ips)
	}
}

func TestAuditLogBounded(t *testing.T) {
	a := &auditLog{}
	a.useStore(openTestStore(t, filepath.Join(t.TempDir(), "relay.db")))
	for i := 0; i < auditMaxEvents+17; i++ {
		a.add(auditEvent{Kind: "login_fail", Actor: fmt.Sprintf("user%d@example.com", i), Detail: "x"})
	}
	events := a.recent(auditMaxEvents * 2)
	if len(events) != auditMaxEvents {
		t.Fatalf("audit table kept %d events, want %d", len(events), auditMaxEvents)
	}
	if got, want := events[0].Actor, fmt.Sprintf("user%d@example.com", auditMaxEvents+16); got != want {
		t.Fatalf("newest event = %q, want %q", got, want)
	}
	if got, want := events[len(events)-1].Actor, fmt.Sprintf("user%d@example.com", 17); got != want {
		t.Fatalf("oldest event = %q, want %q", got, want)
	}
}

func TestAuditCleanText(t *testing.T) {
	if got := cleanAuditText("  a\nb\r\tc\x00  ", 8); got != "abc" {
		t.Fatalf("control characters not stripped: %q", got)
	}
	long := strings.Repeat("x", 1000)
	if got := []rune(cleanAuditText(long, 16)); len(got) != 16 {
		t.Fatalf("length cap = %d runes, want 16", len(got))
	}
}
