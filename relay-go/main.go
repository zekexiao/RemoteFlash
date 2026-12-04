package main

import (
	"context"
	"crypto/ed25519"
	"encoding/base64"
	"flag"
	"fmt"
	"log"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"
)

func main() {
	cfg := config{
		port:      47810,
		stateFile: "remoteflash_master.state",
		adminAddr: "127.0.0.1:8081",
	}
	var accountPubB64, accountPubFile, forgetID string
	flag.IntVar(&cfg.port, "port", cfg.port, "UDP and TCP listen port")
	flag.StringVar(&cfg.forwarderSecret, "forwarder-secret", "", "shared secret for forwarder Hello authentication")
	flag.StringVar(&cfg.accessKey, "access-key", "", "deployment access key for Register/LookupId")
	flag.StringVar(&cfg.tokenSecret, "token-secret", "", "HMAC secret for relay pairing tokens (defaults to forwarder-secret)")
	flag.StringVar(&accountPubB64, "account-pubkey", "", "base64 ed25519 public key of the account control plane")
	flag.StringVar(&accountPubFile, "account-pubkey-file", "", "file containing the base64 account public key")
	flag.StringVar(&cfg.stateFile, "state-file", cfg.stateFile, "SQLite database path, or legacy text state file to import (empty disables persistence)")
	flag.StringVar(&cfg.dbPath, "db", "", "SQLite database path (overrides --state-file)")
	flag.StringVar(&cfg.adminAddr, "admin-addr", cfg.adminAddr, "admin and account HTTP listen address")
	flag.StringVar(&cfg.adminKey, "admin-key", "", "admin bearer key (required for non-loopback admin-addr)")
	flag.StringVar(&cfg.accountDir, "account-dir", "", "directory for the built-in account control plane (empty disables)")
	flag.IntVar(&cfg.ticketTTL, "ticket-ttl", accountTicketTTL, "session ticket lifetime in seconds")
	flag.StringVar(&forgetID, "forget-id", "", "remove a device id binding and exit")
	flag.Parse()
	stateFileSet := false
	flag.Visit(func(f *flag.Flag) {
		if f.Name == "state-file" {
			stateFileSet = true
		}
	})

	if cfg.port <= 0 || cfg.port > 65535 {
		log.Fatalf("invalid port %d", cfg.port)
	}
	if cfg.tokenSecret == "" {
		cfg.tokenSecret = cfg.forwarderSecret
	}
	if accountPubFile != "" {
		data, err := os.ReadFile(accountPubFile)
		if err != nil {
			log.Fatalf("cannot read account public key: %v", err)
		}
		accountPubB64 = strings.TrimSpace(string(data))
	}
	if accountPubB64 != "" {
		raw, err := base64.StdEncoding.DecodeString(accountPubB64)
		if err != nil || len(raw) != ed25519.PublicKeySize {
			log.Fatalf("--account-pubkey must be a base64 ed25519 public key")
		}
		cfg.accountPub = ed25519.PublicKey(raw)
	}
	if cfg.adminAddr != "" && cfg.adminKey == "" {
		if !strings.HasPrefix(cfg.adminAddr, "127.") && !strings.HasPrefix(cfg.adminAddr, "localhost") &&
			!strings.HasPrefix(cfg.adminAddr, "[::1]") {
			log.Fatalf("--admin-key is required when --admin-addr is not loopback")
		}
	}
	if cfg.ticketTTL <= 0 {
		log.Fatalf("--ticket-ttl must be positive")
	}

	dbPath := cfg.dbPath
	if dbPath == "" {
		dbPath = cfg.stateFile
	}
	st, err := openStore(dbPath)
	if err != nil {
		log.Fatalf("database: %v", err)
	}
	defer func() {
		if err := st.Close(); err != nil {
			log.Printf("close database: %v", err)
		}
	}()
	if st != nil && stateFileSet && cfg.stateFile != "" && cfg.stateFile != dbPath {
		// An explicit --db alongside an explicitly passed --state-file keeps
		// the bindings from the text-format file.
		if err := st.importLegacyStateFile(cfg.stateFile); err != nil {
			log.Fatalf("legacy state file: %v", err)
		}
	}

	var account *accountService
	if cfg.accountDir != "" {
		if cfg.adminAddr == "" {
			log.Fatalf("--account-dir requires --admin-addr for the account HTTP endpoints")
		}
		if st == nil {
			log.Fatalf("--account-dir requires a database path (--db or --state-file)")
		}
		var err error
		account, err = newAccountService(cfg.accountDir, cfg.ticketTTL, st)
		if err != nil {
			log.Fatalf("account control plane: %v", err)
		}
		if len(cfg.accountPub) > 0 && !cfg.accountPub.Equal(account.public) {
			log.Fatalf("--account-pubkey does not match the signing key in --account-dir")
		}
		cfg.accountPub = account.public
		fmt.Printf("account control plane enabled (public key %s)\n",
			base64.StdEncoding.EncodeToString(account.public))
	}

	m := newMaster(cfg)
	m.store = st
	m.account = account
	m.audit.useStore(st)
	if err := m.loadBindings(); err != nil {
		log.Fatalf("cannot load bindings: %v", err)
	}
	if forgetID != "" {
		if !validID(forgetID) {
			log.Fatalf("invalid device id %q", forgetID)
		}
		if !m.forgetID(forgetID) {
			log.Fatalf("id %s is not bound", forgetID)
		}
		fmt.Printf("forgot identity binding for id %s\n", forgetID)
		return
	}
	if len(cfg.accountPub) > 0 && account == nil {
		fmt.Printf("account authentication enabled (ed25519 tickets required)\n")
	} else if cfg.accessKey != "" {
		fmt.Printf("deployment access key enabled\n")
	}
	if cfg.tokenSecret != "" {
		fmt.Printf("relay tokens are HMAC-protected\n")
	}

	admin, err := m.startAdmin()
	if err != nil {
		log.Fatalf("admin server: %v", err)
	}
	addr := fmt.Sprintf("0.0.0.0:%d", cfg.port)
	if err := m.start(addr, addr, cfg.port+2); err != nil {
		log.Fatalf("relay server: %v", err)
	}
	if admin != nil {
		fmt.Printf("admin console: http://%s/\n", cfg.adminAddr)
	}

	stop := make(chan os.Signal, 1)
	signal.Notify(stop, os.Interrupt, syscall.SIGTERM)
	<-stop
	log.Printf("shutting down")
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	if admin != nil {
		_ = admin.Shutdown(ctx)
	}
	m.close()
}
