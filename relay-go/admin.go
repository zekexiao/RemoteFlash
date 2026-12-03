package main

import (
	"crypto/subtle"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"sort"
	"strings"
	"time"
)

//go:embed admin.html
var adminHTML []byte

type hostStatus struct {
	ID              string `json:"id"`
	Endpoint        string `json:"endpoint"`
	LastSeenSeconds int64  `json:"lastSeenSeconds"`
	Key             string `json:"key"`
	Account         bool   `json:"account"`
	MaxBitrateMbps  uint16 `json:"maxBitrateMbps"`
}

type forwarderStatus struct {
	Endpoint        string `json:"endpoint"`
	LastSeenSeconds int64  `json:"lastSeenSeconds"`
}

type statusResponse struct {
	UptimeSeconds     int64             `json:"uptimeSeconds"`
	Pairs             uint64            `json:"pairs"`
	Bindings          int               `json:"bindings"`
	HostsUDP          []hostStatus      `json:"hostsUdp"`
	HostsTCP          []hostStatus      `json:"hostsTcp"`
	ForwardersUDP     []forwarderStatus `json:"forwardersUdp"`
	ForwardersTCP     []forwarderStatus `json:"forwardersTcp"`
	AccountConfigured bool              `json:"accountConfigured"`
}

func (m *master) status() statusResponse {
	now := time.Now()
	m.mu.Lock()
	defer m.mu.Unlock()
	out := statusResponse{
		UptimeSeconds:     int64(now.Sub(m.started).Seconds()),
		Pairs:             m.pairs,
		Bindings:          len(m.bindings),
		AccountConfigured: m.account != nil,
		HostsUDP:          []hostStatus{},
		HostsTCP:          []hostStatus{},
		ForwardersUDP:     []forwarderStatus{},
		ForwardersTCP:     []forwarderStatus{},
	}
	for id, reg := range m.hostsUDP {
		out.HostsUDP = append(out.HostsUDP, hostStatus{
			ID:              id,
			Endpoint:        reg.addr.String(),
			LastSeenSeconds: int64(now.Sub(reg.lastSeen).Seconds()),
			Key:             hex.EncodeToString(reg.hostKey[:4]),
			Account:         reg.account,
			MaxBitrateMbps:  reg.maxBitrate,
		})
	}
	for id, reg := range m.hostsTCP {
		out.HostsTCP = append(out.HostsTCP, hostStatus{
			ID:              id,
			Endpoint:        reg.conn.conn.RemoteAddr().String(),
			LastSeenSeconds: int64(now.Sub(reg.lastSeen).Seconds()),
			Key:             hex.EncodeToString(reg.hostKey[:4]),
			Account:         reg.account,
			MaxBitrateMbps:  reg.maxBitrate,
		})
	}
	for _, fwd := range m.fwdUDP {
		out.ForwardersUDP = append(out.ForwardersUDP, forwarderStatus{
			Endpoint:        fwd.addr.String(),
			LastSeenSeconds: int64(now.Sub(fwd.lastSeen).Seconds()),
		})
	}
	for _, fwd := range m.fwdTCP {
		out.ForwardersTCP = append(out.ForwardersTCP, forwarderStatus{
			Endpoint:        fwd.endpoint.String(),
			LastSeenSeconds: int64(now.Sub(fwd.lastSeen).Seconds()),
		})
	}
	sort.Slice(out.HostsUDP, func(i, j int) bool { return out.HostsUDP[i].ID < out.HostsUDP[j].ID })
	sort.Slice(out.HostsTCP, func(i, j int) bool { return out.HostsTCP[i].ID < out.HostsTCP[j].ID })
	sort.Slice(out.ForwardersUDP, func(i, j int) bool { return out.ForwardersUDP[i].Endpoint < out.ForwardersUDP[j].Endpoint })
	sort.Slice(out.ForwardersTCP, func(i, j int) bool { return out.ForwardersTCP[i].Endpoint < out.ForwardersTCP[j].Endpoint })
	return out
}

func remoteIsLoopback(remote string) bool {
	host, _, err := net.SplitHostPort(remote)
	if err != nil {
		host = remote
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

func (m *master) adminAllowed(r *http.Request) bool {
	if m.cfg.adminKey == "" {
		return remoteIsLoopback(r.RemoteAddr)
	}
	key := ""
	if header := r.Header.Get("Authorization"); strings.HasPrefix(header, "Bearer ") {
		key = strings.TrimSpace(strings.TrimPrefix(header, "Bearer "))
	}
	if key == "" {
		key = r.Header.Get("X-Admin-Key")
	}
	return subtle.ConstantTimeCompare([]byte(key), []byte(m.cfg.adminKey)) == 1
}

func (m *master) startAdmin() (*http.Server, error) {
	if m.cfg.adminAddr == "" {
		return nil, nil
	}
	host, _, err := net.SplitHostPort(m.cfg.adminAddr)
	if err != nil {
		return nil, fmt.Errorf("invalid admin address %q: %w", m.cfg.adminAddr, err)
	}
	ip := net.ParseIP(host)
	if m.cfg.adminKey == "" && host != "localhost" && (ip == nil || !ip.IsLoopback()) {
		return nil, fmt.Errorf("--admin-key is required when --admin-addr is not loopback")
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Header().Set("Cache-Control", "no-store")
		_, _ = w.Write(adminHTML)
	})
	mux.HandleFunc("/api/status", func(w http.ResponseWriter, r *http.Request) {
		if !m.adminAllowed(r) {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		writeJSON(w, http.StatusOK, m.status())
	})
	mux.HandleFunc("/api/forget-id", func(w http.ResponseWriter, r *http.Request) {
		if !m.adminAllowed(r) {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		if r.Method != http.MethodPost {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		var req struct {
			ID string `json:"id"`
		}
		if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil || !validID(req.ID) {
			http.Error(w, "bad request", http.StatusBadRequest)
			return
		}
		if !m.forgetID(req.ID) {
			http.Error(w, "id is not bound", http.StatusNotFound)
			return
		}
		m.audit.record(auditEvent{Kind: "admin", Actor: "admin", Detail: "forget-id " + req.ID,
			Remote: requestHost(r)})
		writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
	})
	mux.HandleFunc("/api/audit", func(w http.ResponseWriter, r *http.Request) {
		if !m.adminAllowed(r) {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		if r.Method != http.MethodGet {
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"events": m.audit.recent(100)})
	})
	if m.account != nil {
		mux.HandleFunc("/healthz", m.handleAccount)
		mux.HandleFunc("/v1/", m.handleAccount)
	}

	server := &http.Server{
		Addr:              m.cfg.adminAddr,
		Handler:           securityHeaders(mux),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       15 * time.Second,
		WriteTimeout:      15 * time.Second,
	}
	go func() {
		if err := server.ListenAndServe(); err != nil && err != http.ErrServerClosed {
			fmt.Printf("admin server failed: %v\n", err)
		}
	}()
	return server, nil
}

func securityHeaders(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("X-Content-Type-Options", "nosniff")
		w.Header().Set("X-Frame-Options", "DENY")
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'")
		next.ServeHTTP(w, r)
	})
}

func writeJSON(w http.ResponseWriter, code int, value any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(value)
}
