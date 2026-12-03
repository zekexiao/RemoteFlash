package main

import (
	"bufio"
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	registrationTTL   = 35 * time.Second
	forwarderTTL      = 20 * time.Second
	maxRegistrations  = 4096
	maxControlPerIP   = 60
	controlWindow     = time.Second
	maxTCPRecords     = 128
	maxRequestProofs  = 524288
	registerProofSkew = 30
)

type config struct {
	port            int
	forwarderSecret string
	accessKey       string
	tokenSecret     string
	accountPub      ed25519.PublicKey
	stateFile       string
	adminAddr       string
	adminKey        string
	// accountDir enables the built-in account control plane. Its signing key
	// supplies accountPub, so the relay requires account certificates/tickets.
	accountDir string
	ticketTTL  int
}

type registerAuth struct {
	account    bool
	tenantID   [16]byte
	maxBitrate uint16
}

type udpRegistration struct {
	addr       *net.UDPAddr
	lastSeen   time.Time
	hostKey    [identityKeySize]byte
	tenantID   [16]byte
	maxBitrate uint16
	account    bool
}

type tcpRegistration struct {
	conn       *tcpConn
	id         string
	lastSeen   time.Time
	hostKey    [identityKeySize]byte
	tenantID   [16]byte
	maxBitrate uint16
	account    bool
}

type udpForwarder struct {
	addr     *net.UDPAddr
	lastSeen time.Time
}

type tcpForwarder struct {
	conn     *tcpConn
	endpoint *net.TCPAddr
	lastSeen time.Time
}

type ipWindow struct {
	count int
	start time.Time
}

type master struct {
	cfg config

	mu            sync.Mutex
	hostsUDP      map[string]*udpRegistration
	hostsTCP      map[string]*tcpRegistration
	fwdUDP        map[string]*udpForwarder
	fwdTCP        map[string]*tcpForwarder
	bindings      map[string][identityKeySize]byte
	nextFwdUDP    int
	nextFwdTCP    int
	controlByIP   map[string]*ipWindow
	requestProofs map[[sha256.Size]byte]uint64
	pairs         uint64
	started       time.Time

	account *accountService
	audit   auditLog
	logins  loginLimiter

	udpConn   *net.UDPConn
	probeConn *net.UDPConn
	tcpListen *net.TCPListener
}

func newMaster(cfg config) *master {
	return &master{
		cfg:           cfg,
		hostsUDP:      make(map[string]*udpRegistration),
		hostsTCP:      make(map[string]*tcpRegistration),
		fwdUDP:        make(map[string]*udpForwarder),
		fwdTCP:        make(map[string]*tcpForwarder),
		bindings:      make(map[string][identityKeySize]byte),
		controlByIP:   make(map[string]*ipWindow),
		requestProofs: make(map[[sha256.Size]byte]uint64),
		started:       time.Now(),
	}
}

func (m *master) allowControl(ip string) bool {
	now := time.Now()
	m.mu.Lock()
	defer m.mu.Unlock()
	entry, ok := m.controlByIP[ip]
	if !ok || now.Sub(entry.start) > controlWindow {
		m.controlByIP[ip] = &ipWindow{count: 1, start: now}
		return true
	}
	if entry.count >= maxControlPerIP {
		return false
	}
	entry.count++
	return true
}

func (m *master) pickForwarderUDP() (*udpForwarder, bool) {
	if len(m.fwdUDP) == 0 {
		return nil, false
	}
	keys := make([]string, 0, len(m.fwdUDP))
	for key := range m.fwdUDP {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	key := keys[m.nextFwdUDP%len(keys)]
	m.nextFwdUDP++
	return m.fwdUDP[key], true
}

func (m *master) pickForwarderTCP() (*tcpForwarder, bool) {
	if len(m.fwdTCP) == 0 {
		return nil, false
	}
	keys := make([]string, 0, len(m.fwdTCP))
	for key := range m.fwdTCP {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	key := keys[m.nextFwdTCP%len(keys)]
	m.nextFwdTCP++
	return m.fwdTCP[key], true
}

func (m *master) loadBindings() error {
	if m.cfg.stateFile == "" {
		return nil
	}
	data, err := os.ReadFile(m.cfg.stateFile)
	if err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		return err
	}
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
		m.bindings[fields[0]] = key
	}
	log.Printf("loaded %d device id bindings from %s", len(m.bindings), m.cfg.stateFile)
	return nil
}

func (m *master) saveBindingsLocked() {
	if m.cfg.stateFile == "" {
		return
	}
	parent := filepath.Dir(m.cfg.stateFile)
	if parent != "." {
		_ = os.MkdirAll(parent, 0o755)
	}
	var builder strings.Builder
	for id, key := range m.bindings {
		builder.WriteString(id)
		builder.WriteByte(' ')
		builder.WriteString(hex.EncodeToString(key[:]))
		builder.WriteByte('\n')
	}
	tmp := m.cfg.stateFile + ".tmp"
	if err := os.WriteFile(tmp, []byte(builder.String()), 0o600); err != nil {
		log.Printf("cannot write state file: %v", err)
		return
	}
	if err := os.Rename(tmp, m.cfg.stateFile); err != nil {
		log.Printf("cannot replace state file: %v", err)
	}
}

func (m *master) updateBinding(id string, hostKey [identityKeySize]byte, account bool) (status, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	bound, ok := m.bindings[id]
	if !ok {
		m.bindings[id] = hostKey
		m.saveBindingsLocked()
		return statusOK, true
	}
	if bound == hostKey {
		return statusOK, true
	}
	if !account {
		return statusIDMismatch, false
	}
	m.bindings[id] = hostKey
	m.saveBindingsLocked()
	return statusOK, true
}

func (m *master) forgetID(id string) bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.bindings[id]; !ok {
		return false
	}
	delete(m.bindings, id)
	m.saveBindingsLocked()
	return true
}

// Internal outcome: silently discard duplicate requests, including UDP duplicates.
const statusDiscard status = 255

func (m *master) rememberRequest(msg []byte, expires uint64) bool {
	digest := sha256.Sum256(msg)
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, seen := m.requestProofs[digest]; seen || len(m.requestProofs) >= maxRequestProofs {
		return false
	}
	m.requestProofs[digest] = expires
	return true
}

func (m *master) authorizeRegister(msg []byte, id string, hostKey []byte) (registerAuth, status, bool) {
	credential := msg
	if len(m.cfg.accountPub) > 0 {
		const accountRegisterSize = registerSize + authHeaderSize + deviceCertSize
		if len(msg) != accountRegisterSize+registerProofSize {
			return registerAuth{}, statusUnauthorized, false
		}
		credential = msg[:accountRegisterSize]
	}
	info, ok := verifyAuth(credential, registerSize, m.cfg.accessKey, m.cfg.accountPub)
	if !ok {
		return registerAuth{}, statusUnauthorized, false
	}
	if len(m.cfg.accountPub) > 0 {
		if info.mode != authAccount {
			return registerAuth{}, statusUnauthorized, false
		}
		cert, ok := decodeDeviceCert(info.payload)
		if !ok || cert.deviceID != id || !bytes.Equal(cert.hostKey[:], hostKey) ||
			cert.issuedAt > nowSec()+authTimestampSkewSec || cert.notAfter <= cert.issuedAt || cert.notAfter < nowSec() {
			return registerAuth{}, statusUnauthorized, false
		}
		if m.account != nil && m.account.revokedCert(cert.deviceID, cert.tenantID[:], cert.issuedAt) {
			return registerAuth{}, statusUnauthorized, false
		}
		now := nowSec()
		if info.timestamp < now-registerProofSkew || info.timestamp > now+registerProofSkew {
			return registerAuth{}, statusUnauthorized, false
		}
		unsigned := msg[:len(msg)-ed25519.SignatureSize]
		if !ed25519.Verify(ed25519.PublicKey(hostKey), unsigned, msg[len(unsigned):]) {
			return registerAuth{}, statusUnauthorized, false
		}
		if !m.rememberRequest(unsigned, info.timestamp+registerProofSkew) {
			return registerAuth{}, statusDiscard, false
		}
		return registerAuth{account: true, tenantID: cert.tenantID, maxBitrate: cert.maxBitrate}, statusOK, true
	}
	if m.cfg.accessKey != "" && info.mode != authAccessKey {
		return registerAuth{}, statusUnauthorized, false
	}
	if info.mode == authAccessKey && !m.rememberRequest(msg, info.timestamp+authTimestampSkewSec) {
		return registerAuth{}, statusDiscard, false
	}
	return registerAuth{}, statusOK, true
}

func (m *master) authorizeLookup(msg []byte, id string) (registerAuth, status, bool) {
	info, ok := verifyAuth(msg, lookupIDSize, m.cfg.accessKey, m.cfg.accountPub)
	if !ok {
		return registerAuth{}, statusUnauthorized, false
	}
	if len(m.cfg.accountPub) > 0 {
		if info.mode != authAccount {
			return registerAuth{}, statusUnauthorized, false
		}
		ticket, ok := decodeSessionTicket(info.payload)
		if !ok || ticket.deviceID != id || ticket.issuedAt > nowSec()+authTimestampSkewSec ||
			ticket.notAfter <= ticket.issuedAt || ticket.notAfter < nowSec() {
			return registerAuth{}, statusUnauthorized, false
		}
		if m.account != nil &&
			m.account.revokedTicket(ticket.deviceID, ticket.userID[:], ticket.tenantID[:], ticket.issuedAt) {
			return registerAuth{}, statusUnauthorized, false
		}
		return registerAuth{account: true, tenantID: ticket.tenantID, maxBitrate: ticket.maxBitrate}, statusOK, true
	}
	if m.cfg.accessKey != "" && info.mode != authAccessKey {
		return registerAuth{}, statusUnauthorized, false
	}
	if info.mode == authAccessKey && !m.rememberRequest(msg, info.timestamp+authTimestampSkewSec) {
		return registerAuth{}, statusDiscard, false
	}
	return registerAuth{}, statusOK, true
}

func (m *master) sendUDP(conn *net.UDPConn, msg []byte, addr *net.UDPAddr) {
	if conn == nil || addr == nil {
		return
	}
	if _, err := conn.WriteToUDP(msg, addr); err != nil {
		log.Printf("udp send to %s failed: %v", addr, err)
	}
}

func (m *master) handleUDP(data []byte, from *net.UDPAddr) {
	if len(data) < headerSize || !isControl(data) {
		return
	}
	if !m.allowControl(from.IP.String()) {
		return
	}
	switch messageType(data[4]) {
	case msgRegister:
		m.handleUDPRegister(data, from)
	case msgLookupID:
		m.handleUDPLookup(data, from)
	case msgForwarderHello:
		m.handleUDPForwarderHello(data, from)
	case msgNatProbe:
		m.handleNatProbe(data, from, false)
	}
}

func (m *master) handleUDPRegister(data []byte, from *net.UDPAddr) {
	if len(data) < registerSize {
		return
	}
	id := string(data[5 : 5+idSize])
	if !validID(id) {
		return
	}
	hostKey := data[5+idSize : 5+idSize+identityKeySize]
	auth, st, ok := m.authorizeRegister(data, id, hostKey)
	if !ok {
		if st == statusDiscard {
			return
		}
		m.sendUDP(m.udpConn, writeRegisterAck(st), from)
		log.Printf("udp registration rejected: id %s from %s", id, from)
		return
	}
	var key [identityKeySize]byte
	copy(key[:], hostKey)
	if st, ok = m.updateBinding(id, key, auth.account); !ok {
		m.sendUDP(m.udpConn, writeRegisterAck(st), from)
		log.Printf("udp registration id %s: identity key mismatch", id)
		return
	}

	m.mu.Lock()
	existing, exists := m.hostsUDP[id]
	if exists && existing.addr.String() != from.String() && time.Since(existing.lastSeen) < 10*time.Second {
		m.mu.Unlock()
		m.sendUDP(m.udpConn, writeRegisterAck(statusIDCollision), from)
		return
	}
	if !exists && len(m.hostsUDP) >= maxRegistrations {
		m.mu.Unlock()
		log.Printf("udp registration table full, ignoring id %s", id)
		return
	}
	m.hostsUDP[id] = &udpRegistration{
		addr:       from,
		lastSeen:   time.Now(),
		hostKey:    key,
		tenantID:   auth.tenantID,
		maxBitrate: auth.maxBitrate,
		account:    auth.account,
	}
	m.mu.Unlock()
	if !exists {
		log.Printf("udp registered id %s at %s", id, from)
	}
	m.sendUDP(m.udpConn, writeRegisterAck(statusOK), from)
}

func (m *master) handleUDPLookup(data []byte, from *net.UDPAddr) {
	if len(data) < lookupIDSize {
		return
	}
	id := string(data[5 : 5+idSize])
	if _, st, ok := m.authorizeLookup(data, id); !ok {
		if st == statusDiscard {
			return
		}
		m.sendUDP(m.udpConn, writeLookupReply(st), from)
		log.Printf("udp lookup rejected: id %s from %s", id, from)
		return
	}
	m.mu.Lock()
	host, ok := m.hostsUDP[id]
	if !ok || time.Since(host.lastSeen) > registrationTTL {
		m.mu.Unlock()
		m.sendUDP(m.udpConn, writeLookupReply(statusNotFound), from)
		log.Printf("udp lookup miss: id %s from %s", id, from)
		return
	}
	fwd, ok := m.pickForwarderUDP()
	if !ok {
		m.mu.Unlock()
		m.sendUDP(m.udpConn, writeLookupReply(statusNoForwarder), from)
		return
	}
	token := make([]byte, tokenSize)
	if _, err := rand.Read(token); err != nil {
		m.mu.Unlock()
		log.Printf("random token generation failed: %v", err)
		return
	}
	var mac []byte
	if m.cfg.tokenSecret != "" {
		mac = tokenMAC(token, m.cfg.tokenSecret)
	}
	hostAddr := host.addr
	hostKey := host.hostKey
	fwdAddr := fwd.addr
	m.pairs++
	m.mu.Unlock()

	ip4 := fwdAddr.IP.To4()
	if ip4 == nil {
		log.Printf("forwarder %s has no IPv4 address", fwdAddr)
		return
	}
	port := make([]byte, 2)
	binary.BigEndian.PutUint16(port, uint16(fwdAddr.Port))
	m.sendUDP(m.udpConn, writeLookupReplyOK(token, mac, ip4, port, hostKey[:]), from)
	m.sendUDP(m.udpConn, writePairOffer(token, mac, ip4, port), hostAddr)

	sendPeer := func(dst *net.UDPAddr, peer *net.UDPAddr) {
		peerIP := peer.IP.To4()
		if peerIP == nil {
			return
		}
		peerPort := make([]byte, 2)
		binary.BigEndian.PutUint16(peerPort, uint16(peer.Port))
		m.sendUDP(m.udpConn, writePeerInfo(peerIP, peerPort), dst)
	}
	sendPeer(from, hostAddr)
	sendPeer(hostAddr, from)
	log.Printf("udp paired %s with id %s host %s via forwarder %s", from, id, hostAddr, fwdAddr)
}

func (m *master) handleUDPForwarderHello(data []byte, from *net.UDPAddr) {
	if len(data) < forwarderHelloSize || !verifyForwarderHello(data, m.cfg.forwarderSecret) {
		log.Printf("rejected unauthenticated forwarder hello from %s", from)
		return
	}
	port := int(binary.BigEndian.Uint16(data[5:7]))
	advIP := net.IP(data[7:11]).To4()
	if advIP == nil || advIP.Equal(net.IPv4zero) {
		advIP = from.IP.To4()
	}
	if advIP == nil {
		return
	}
	addr := &net.UDPAddr{IP: advIP, Port: port}
	key := addr.String()
	m.mu.Lock()
	_, existed := m.fwdUDP[key]
	m.fwdUDP[key] = &udpForwarder{addr: addr, lastSeen: time.Now()}
	m.mu.Unlock()
	if !existed {
		log.Printf("udp forwarder joined: %s", key)
	}
}

func (m *master) handleNatProbe(data []byte, from *net.UDPAddr, secondary bool) {
	if len(data) < natProbeSize {
		return
	}
	ip4 := from.IP.To4()
	if ip4 == nil {
		return
	}
	port := make([]byte, 2)
	binary.BigEndian.PutUint16(port, uint16(from.Port))
	reply := writeNatReply(data[5:9], ip4, port)
	if secondary {
		if m.probeConn != nil {
			m.sendUDP(m.probeConn, reply, from)
		}
		return
	}
	m.sendUDP(m.udpConn, reply, from)
	if m.probeConn != nil {
		m.sendUDP(m.probeConn, reply, from)
	}
}

func (m *master) runUDP(conn *net.UDPConn) {
	buf := make([]byte, 2048)
	for {
		n, from, err := conn.ReadFromUDP(buf)
		if err != nil {
			if strings.Contains(err.Error(), "use of closed") {
				return
			}
			log.Printf("udp read failed: %v", err)
			continue
		}
		if n == 0 {
			continue
		}
		copyBuf := make([]byte, n)
		copy(copyBuf, buf[:n])
		m.handleUDP(copyBuf, from)
	}
}

func (m *master) runProbeUDP(conn *net.UDPConn) {
	buf := make([]byte, 2048)
	for {
		n, from, err := conn.ReadFromUDP(buf)
		if err != nil {
			if strings.Contains(err.Error(), "use of closed") {
				return
			}
			log.Printf("probe udp read failed: %v", err)
			continue
		}
		if n < natProbeSize || !isControl(buf[:n]) || messageType(buf[4]) != msgNatProbe {
			continue
		}
		m.handleNatProbe(buf[:n], from, true)
	}
}

type tcpConn struct {
	conn *net.TCPConn
	mu   sync.Mutex
}

func (c *tcpConn) writeRecord(rec []byte) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	frame := make([]byte, 2+len(rec))
	binary.LittleEndian.PutUint16(frame, uint16(len(rec)))
	copy(frame[2:], rec)
	_, err := c.conn.Write(frame)
	return err
}

type tcpConnState struct {
	windowStart  time.Time
	records      int
	registeredID string
}

func (m *master) allowTCPRecord(st *tcpConnState) bool {
	now := time.Now()
	if now.Sub(st.windowStart) > time.Second {
		st.windowStart = now
		st.records = 0
	}
	st.records++
	return st.records <= maxTCPRecords
}

func (m *master) handleTCPConn(c *net.TCPConn) {
	_ = c.SetNoDelay(true)
	peer := &tcpConn{conn: c}
	st := &tcpConnState{windowStart: time.Now()}
	defer func() {
		_ = c.Close()
		m.onTCPClosed(peer)
	}()
	reader := bufio.NewReaderSize(c, 4096)
	for {
		var header [2]byte
		if _, err := io.ReadFull(reader, header[:]); err != nil {
			return
		}
		size := int(binary.LittleEndian.Uint16(header[:]))
		if size == 0 || size > maxRecordSize {
			return
		}
		rec := make([]byte, size)
		if _, err := io.ReadFull(reader, rec); err != nil {
			return
		}
		if !m.allowTCPRecord(st) {
			log.Printf("tcp record flood on a control connection, closing")
			return
		}
		if !isControl(rec) {
			return
		}
		switch messageType(rec[4]) {
		case msgRegister:
			m.handleTCPRegister(peer, st, rec)
		case msgLookupID:
			m.handleTCPLookup(peer, rec)
		case msgForwarderHello:
			m.handleTCPForwarderHello(peer, rec)
		}
	}
}

func (m *master) handleTCPRegister(peer *tcpConn, st *tcpConnState, data []byte) {
	if len(data) < registerSize {
		return
	}
	id := string(data[5 : 5+idSize])
	if !validID(id) {
		return
	}
	if st.registeredID != "" && st.registeredID != id {
		log.Printf("tcp connection attempted a second id %s, closing", id)
		_ = peer.conn.Close()
		return
	}
	hostKey := data[5+idSize : 5+idSize+identityKeySize]
	auth, code, ok := m.authorizeRegister(data, id, hostKey)
	if !ok {
		if code == statusDiscard {
			return
		}
		_ = peer.writeRecord(writeRegisterAck(code))
		return
	}
	var key [identityKeySize]byte
	copy(key[:], hostKey)
	if code, ok = m.updateBinding(id, key, auth.account); !ok {
		_ = peer.writeRecord(writeRegisterAck(code))
		return
	}
	m.mu.Lock()
	existing, exists := m.hostsTCP[id]
	if exists && existing.conn != peer && time.Since(existing.lastSeen) < 10*time.Second {
		m.mu.Unlock()
		_ = peer.writeRecord(writeRegisterAck(statusIDCollision))
		return
	}
	if !exists && len(m.hostsTCP) >= maxRegistrations {
		m.mu.Unlock()
		_ = peer.conn.Close()
		return
	}
	if exists {
		delete(m.hostsTCP, id)
	}
	m.hostsTCP[id] = &tcpRegistration{
		conn:       peer,
		id:         id,
		lastSeen:   time.Now(),
		hostKey:    key,
		tenantID:   auth.tenantID,
		maxBitrate: auth.maxBitrate,
		account:    auth.account,
	}
	st.registeredID = id
	m.mu.Unlock()
	if !exists {
		log.Printf("tcp registered id %s from %s", id, peer.conn.RemoteAddr())
	}
	_ = peer.writeRecord(writeRegisterAck(statusOK))
}

func (m *master) handleTCPLookup(peer *tcpConn, data []byte) {
	if len(data) < lookupIDSize {
		return
	}
	id := string(data[5 : 5+idSize])
	if _, code, ok := m.authorizeLookup(data, id); !ok {
		if code == statusDiscard {
			return
		}
		_ = peer.writeRecord(writeLookupReply(code))
		return
	}
	m.mu.Lock()
	host, ok := m.hostsTCP[id]
	if !ok || time.Since(host.lastSeen) > registrationTTL {
		m.mu.Unlock()
		_ = peer.writeRecord(writeLookupReply(statusNotFound))
		return
	}
	fwd, ok := m.pickForwarderTCP()
	if !ok {
		m.mu.Unlock()
		_ = peer.writeRecord(writeLookupReply(statusNoForwarder))
		return
	}
	token := make([]byte, tokenSize)
	if _, err := rand.Read(token); err != nil {
		m.mu.Unlock()
		return
	}
	var mac []byte
	if m.cfg.tokenSecret != "" {
		mac = tokenMAC(token, m.cfg.tokenSecret)
	}
	hostConn := host.conn
	hostKey := host.hostKey
	ip4 := fwd.endpoint.IP.To4()
	port := uint16(fwd.endpoint.Port)
	m.pairs++
	m.mu.Unlock()
	if ip4 == nil {
		return
	}
	portBytes := make([]byte, 2)
	binary.BigEndian.PutUint16(portBytes, port)
	_ = peer.writeRecord(writeLookupReplyOK(token, mac, ip4, portBytes, hostKey[:]))
	_ = hostConn.writeRecord(writePairOffer(token, mac, ip4, portBytes))
	log.Printf("tcp paired connection with id %s via forwarder %s", id, fwd.endpoint)
}

func (m *master) handleTCPForwarderHello(peer *tcpConn, data []byte) {
	if len(data) < forwarderHelloSize || !verifyForwarderHello(data, m.cfg.forwarderSecret) {
		log.Printf("rejected unauthenticated tcp forwarder hello")
		_ = peer.conn.Close()
		return
	}
	remote, ok := peer.conn.RemoteAddr().(*net.TCPAddr)
	if !ok {
		return
	}
	port := int(binary.BigEndian.Uint16(data[5:7]))
	advIP := net.IP(data[7:11]).To4()
	if advIP == nil || advIP.Equal(net.IPv4zero) {
		advIP = remote.IP.To4()
	}
	if advIP == nil {
		return
	}
	endpoint := &net.TCPAddr{IP: advIP, Port: port}
	key := endpoint.String()
	m.mu.Lock()
	_, existed := m.fwdTCP[key]
	m.fwdTCP[key] = &tcpForwarder{conn: peer, endpoint: endpoint, lastSeen: time.Now()}
	m.mu.Unlock()
	if !existed {
		log.Printf("tcp forwarder joined: %s", key)
	}
}

func (m *master) onTCPClosed(peer *tcpConn) {
	m.mu.Lock()
	defer m.mu.Unlock()
	for id, reg := range m.hostsTCP {
		if reg.conn == peer {
			delete(m.hostsTCP, id)
		}
	}
	for key, fwd := range m.fwdTCP {
		if fwd.conn == peer {
			delete(m.fwdTCP, key)
		}
	}
}

func (m *master) runTCP(listener *net.TCPListener) {
	for {
		conn, err := listener.AcceptTCP()
		if err != nil {
			if strings.Contains(err.Error(), "use of closed") {
				return
			}
			log.Printf("tcp accept failed: %v", err)
			continue
		}
		go m.handleTCPConn(conn)
	}
}

func (m *master) sweep() {
	now := time.Now()
	m.mu.Lock()
	for digest, expires := range m.requestProofs {
		if expires < uint64(now.Unix()) {
			delete(m.requestProofs, digest)
		}
	}
	for id, reg := range m.hostsUDP {
		if now.Sub(reg.lastSeen) > registrationTTL {
			delete(m.hostsUDP, id)
			log.Printf("udp registration expired: id %s", id)
		}
	}
	for id, reg := range m.hostsTCP {
		if now.Sub(reg.lastSeen) > registrationTTL {
			_ = reg.conn.conn.Close()
			delete(m.hostsTCP, id)
			log.Printf("tcp registration expired: id %s", id)
		}
	}
	for key, fwd := range m.fwdUDP {
		if now.Sub(fwd.lastSeen) > forwarderTTL {
			delete(m.fwdUDP, key)
			log.Printf("udp forwarder expired: %s", key)
		}
	}
	for key, fwd := range m.fwdTCP {
		if now.Sub(fwd.lastSeen) > forwarderTTL {
			_ = fwd.conn.conn.Close()
			delete(m.fwdTCP, key)
			log.Printf("tcp forwarder expired: %s", key)
		}
	}
	for ip, entry := range m.controlByIP {
		if now.Sub(entry.start) > controlWindow*5 {
			delete(m.controlByIP, ip)
		}
	}
	m.mu.Unlock()
}

func (m *master) runSweeper() {
	ticker := time.NewTicker(5 * time.Second)
	defer ticker.Stop()
	lastPrune := time.Now()
	for range ticker.C {
		m.sweep()
		// Expired sessions, enrollments and revocation cutoffs only need to
		// leave the account table once a minute; the relay hot path never
		// waits for that lock.
		if m.account != nil && time.Since(lastPrune) >= time.Minute {
			lastPrune = time.Now()
			m.account.prune()
		}
	}
}

func (m *master) start(udpAddr, tcpAddr string, probePort int) error {
	udp, err := net.ListenUDP("udp4", mustUDPAddr(udpAddr))
	if err != nil {
		return fmt.Errorf("bind UDP %s: %w", udpAddr, err)
	}
	m.udpConn = udp
	log.Printf("remoteflash_master listening on UDP %d (discovery only)", m.cfg.port)
	go m.runUDP(udp)

	if probePort > 0 {
		probe, err := net.ListenUDP("udp4", mustUDPAddr(fmt.Sprintf("0.0.0.0:%d", probePort)))
		if err != nil {
			log.Printf("warning: cannot bind UDP %d, NAT probing degraded: %v", probePort, err)
		} else {
			m.probeConn = probe
			log.Printf("nat probe socket listening on UDP %d", probePort)
			go m.runProbeUDP(probe)
		}
	}

	listener, err := net.ListenTCP("tcp4", mustTCPAddr(tcpAddr))
	if err != nil {
		log.Printf("warning: cannot listen TCP %s, TCP rendezvous unavailable: %v", tcpAddr, err)
	} else {
		m.tcpListen = listener
		log.Printf("remoteflash_master listening on TCP %d (registration/lookup)", m.cfg.port)
		go m.runTCP(listener)
	}
	go m.runSweeper()
	return nil
}

func (m *master) close() {
	if m.udpConn != nil {
		_ = m.udpConn.Close()
	}
	if m.probeConn != nil {
		_ = m.probeConn.Close()
	}
	if m.tcpListen != nil {
		_ = m.tcpListen.Close()
	}
	m.mu.Lock()
	m.saveBindingsLocked()
	m.mu.Unlock()
}

func mustUDPAddr(spec string) *net.UDPAddr {
	addr, err := net.ResolveUDPAddr("udp4", spec)
	if err != nil {
		log.Fatalf("resolve %s: %v", spec, err)
	}
	return addr
}

func mustTCPAddr(spec string) *net.TCPAddr {
	addr, err := net.ResolveTCPAddr("tcp4", spec)
	if err != nil {
		log.Fatalf("resolve %s: %v", spec, err)
	}
	return addr
}

func hostPort(addr string) int {
	_, port, err := net.SplitHostPort(addr)
	if err != nil {
		return 0
	}
	value, _ := strconv.Atoi(port)
	return value
}
