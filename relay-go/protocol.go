package main

import (
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"time"
)

// Wire-compatible with core/include/remoteflash/relay_protocol.h. Keep these
// values in sync with account/server.py and the C++ forwarder.
const (
	magic = "TFR3"

	headerSize      = 5
	idSize          = 9
	tokenSize       = 16
	identityKeySize = 32

	registerSize         = headerSize + idSize + identityKeySize // 46
	registerProofSize    = 16 + ed25519.SignatureSize
	registerAckSize      = headerSize + 1                                   // 6
	lookupIDSize         = headerSize + idSize                              // 14
	lookupReplySize      = headerSize + 1                                   // 6
	lookupReplyOKSize    = headerSize + 1 + tokenSize + 6 + identityKeySize // 60
	lookupReplyOKMacSize = lookupReplyOKSize + relayTokenMACSize            // 92
	pairOfferSize        = headerSize + tokenSize + 6                       // 27
	pairOfferMacSize     = pairOfferSize + relayTokenMACSize                // 59
	bindSize             = headerSize + tokenSize                           // 21
	bindMacSize          = bindSize + relayTokenMACSize                     // 53
	peerInfoSize         = headerSize + 6                                   // 11
	punchSize            = headerSize                                       // 5

	authHeaderSize       = 1 + 8 + 2 // 11
	accessKeyMACSize     = 32
	accessKeyNonceSize   = 16
	accountSignatureSize = ed25519.SignatureSize // 64
	relayTokenMACSize    = 32

	deviceCertType          = 1
	deviceCertSignedSize    = 1 + idSize + identityKeySize + 16 + 8 + 8 + 2 // 76
	deviceCertSize          = deviceCertSignedSize + accountSignatureSize   // 140
	sessionTicketType       = 2
	sessionTicketSignedSize = 1 + idSize + 16 + 16 + 8 + 8 + 2 + 4 + 16      // 80
	sessionTicketSize       = sessionTicketSignedSize + accountSignatureSize // 144

	forwarderHelloSize   = headerSize + 2 + 4 + 8 + 32 // 51
	forwarderHelloTS     = headerSize + 6              // 11
	forwarderHelloMACOff = forwarderHelloTS + 8        // 19

	natProbeSize = headerSize + 4         // 9
	natReplySize = headerSize + 4 + 4 + 2 // 15

	authTimestampSkewSec = 300
	maxRecordSize        = 1400
)

type messageType byte

const (
	msgRegister       messageType = 1
	msgRegisterAck    messageType = 2
	msgLookupID       messageType = 3
	msgLookupReply    messageType = 4
	msgPeerInfo       messageType = 6
	msgPunch          messageType = 7
	msgForwarderHello messageType = 8
	msgPairOffer      messageType = 9
	msgBind           messageType = 10
	msgNatProbe       messageType = 11
	msgNatReply       messageType = 12
)

type status byte

const (
	statusOK           status = 0
	statusNotFound     status = 1
	statusIDCollision  status = 2
	statusNoForwarder  status = 3
	statusUnauthorized status = 4
	statusIDMismatch   status = 5
)

type authMode byte

const (
	authNone      authMode = 0
	authAccessKey authMode = 1
	authAccount   authMode = 2
)

type authInfo struct {
	mode      authMode
	timestamp uint64
	payload   []byte
}

func isControl(data []byte) bool {
	return len(data) >= 4 && string(data[:4]) == magic
}

func validID(id string) bool {
	if len(id) != idSize {
		return false
	}
	for i := 0; i < len(id); i++ {
		if id[i] < '0' || id[i] > '9' {
			return false
		}
	}
	return true
}

func putLe64(dst []byte, v uint64) {
	binary.LittleEndian.PutUint64(dst, v)
}

func putLe32(dst []byte, v uint32) {
	binary.LittleEndian.PutUint32(dst, v)
}

func putLe16(dst []byte, v uint16) {
	binary.LittleEndian.PutUint16(dst, v)
}

func readLe64(src []byte) uint64 { return binary.LittleEndian.Uint64(src) }
func readLe32(src []byte) uint32 { return binary.LittleEndian.Uint32(src) }
func readLe16(src []byte) uint16 { return binary.LittleEndian.Uint16(src) }

func nowSec() uint64 { return uint64(time.Now().Unix()) }

func timestampFresh(ts uint64) bool {
	now := nowSec()
	var skew uint64
	if now > ts {
		skew = now - ts
	} else {
		skew = ts - now
	}
	return skew <= authTimestampSkewSec
}

// hmacSha256 mirrors relay_auth.h: derive a 32-byte key with SHA-256, then
// HMAC-SHA256. This keeps passphrases of any length usable.
func hmacSha256(key string, data []byte) []byte {
	k := sha256.Sum256([]byte(key))
	mac := hmac.New(sha256.New, k[:])
	mac.Write(data)
	return mac.Sum(nil)
}

func tokenMAC(token []byte, secret string) []byte {
	return hmacSha256(secret, token)
}

func verifyTokenMAC(token, mac []byte, secret string) bool {
	if len(secret) == 0 {
		return true
	}
	if len(mac) != relayTokenMACSize {
		return false
	}
	expect := tokenMAC(token, secret)
	return subtle.ConstantTimeCompare(expect, mac) == 1
}

func forwarderHelloMAC(msg []byte, secret string) []byte {
	mac := hmac.New(sha256.New, []byte(secret))
	mac.Write(msg[headerSize:forwarderHelloMACOff])
	return mac.Sum(nil)
}

func verifyForwarderHello(msg []byte, secret string) bool {
	if len(secret) == 0 {
		return true
	}
	if len(msg) < forwarderHelloSize {
		return false
	}
	ts := readLe64(msg[forwarderHelloTS : forwarderHelloTS+8])
	if !timestampFresh(ts) {
		return false
	}
	expect := forwarderHelloMAC(msg, secret)
	return subtle.ConstantTimeCompare(expect, msg[forwarderHelloMACOff:forwarderHelloMACOff+32]) == 1
}

func appendAccessKeyAuth(out []byte, baseLen int, key string, ts uint64) []byte {
	if key == "" {
		return out[:baseLen]
	}
	start := len(out)
	out = append(out, make([]byte, authHeaderSize+accessKeyNonceSize+accessKeyMACSize)...)
	out[start] = byte(authAccessKey)
	putLe64(out[start+1:], ts)
	putLe16(out[start+9:], accessKeyNonceSize)
	signedLen := start + authHeaderSize + accessKeyNonceSize
	if _, err := rand.Read(out[start+authHeaderSize : signedLen]); err != nil {
		return nil
	}
	copy(out[signedLen:], hmacSha256(key, out[:signedLen]))
	return out
}

func appendAccountAuth(out []byte, baseLen int, payload []byte) []byte {
	start := len(out)
	out = append(out, make([]byte, authHeaderSize)...)
	out[start] = byte(authAccount)
	putLe64(out[start+1:], nowSec())
	putLe16(out[start+9:], uint16(len(payload)))
	out = append(out, payload...)
	return out
}

func verifyAuth(msg []byte, baseLen int, accessKey string, accountPub ed25519.PublicKey) (authInfo, bool) {
	if len(msg) == baseLen {
		return authInfo{mode: authNone}, true
	}
	// An open master tolerates credentials a client configured for a keyed
	// deployment.
	if accessKey == "" && len(accountPub) == 0 {
		return authInfo{mode: authNone}, true
	}
	if len(msg) < baseLen+authHeaderSize {
		return authInfo{}, false
	}
	mode := authMode(msg[baseLen])
	ts := readLe64(msg[baseLen+1:])
	payloadLen := int(readLe16(msg[baseLen+9:]))
	extra := 0
	if mode == authAccessKey {
		extra = accessKeyMACSize
	}
	if len(msg) != baseLen+authHeaderSize+payloadLen+extra {
		return authInfo{}, false
	}
	info := authInfo{mode: mode, timestamp: ts}
	switch mode {
	case authAccessKey:
		if accessKey == "" || payloadLen != accessKeyNonceSize || !timestampFresh(ts) {
			return authInfo{}, false
		}
		signedLen := baseLen + authHeaderSize + payloadLen
		expect := hmacSha256(accessKey, msg[:signedLen])
		if subtle.ConstantTimeCompare(expect, msg[signedLen:signedLen+accessKeyMACSize]) != 1 {
			return authInfo{}, false
		}
		return info, true
	case authAccount:
		if len(accountPub) == 0 || payloadLen < accountSignatureSize {
			return authInfo{}, false
		}
		payload := msg[baseLen+authHeaderSize:]
		sig := payload[payloadLen-accountSignatureSize:]
		if !ed25519.Verify(accountPub, payload[:payloadLen-accountSignatureSize], sig) {
			return authInfo{}, false
		}
		info.payload = payload
		return info, true
	default:
		return authInfo{}, false
	}
}

type deviceCert struct {
	deviceID   string
	hostKey    [identityKeySize]byte
	tenantID   [16]byte
	issuedAt   uint64
	notAfter   uint64
	maxBitrate uint16
}

func decodeDeviceCert(p []byte) (deviceCert, bool) {
	var out deviceCert
	if len(p) != deviceCertSize || p[0] != deviceCertType {
		return out, false
	}
	out.deviceID = string(p[1 : 1+idSize])
	copy(out.hostKey[:], p[1+idSize:1+idSize+identityKeySize])
	copy(out.tenantID[:], p[1+idSize+identityKeySize:1+idSize+identityKeySize+16])
	off := 1 + idSize + identityKeySize + 16
	out.issuedAt = readLe64(p[off:])
	out.notAfter = readLe64(p[off+8:])
	out.maxBitrate = readLe16(p[off+16:])
	return out, true
}

type sessionTicket struct {
	deviceID   string
	userID     [16]byte
	tenantID   [16]byte
	issuedAt   uint64
	notAfter   uint64
	maxBitrate uint16
	flags      uint32
	jti        [16]byte
}

func decodeSessionTicket(p []byte) (sessionTicket, bool) {
	var out sessionTicket
	if len(p) != sessionTicketSize || p[0] != sessionTicketType {
		return out, false
	}
	out.deviceID = string(p[1 : 1+idSize])
	copy(out.userID[:], p[1+idSize:1+idSize+16])
	copy(out.tenantID[:], p[1+idSize+16:1+idSize+32])
	off := 1 + idSize + 32
	out.issuedAt = readLe64(p[off:])
	out.notAfter = readLe64(p[off+8:])
	out.maxBitrate = readLe16(p[off+16:])
	out.flags = readLe32(p[off+18:])
	copy(out.jti[:], p[off+22:off+38])
	return out, true
}

func writeRegister(id string, hostKey []byte) []byte {
	out := make([]byte, registerSize)
	copy(out, magic)
	out[4] = byte(msgRegister)
	copy(out[5:], id)
	copy(out[5+idSize:], hostKey)
	return out
}

func writeLookupID(id string) []byte {
	out := make([]byte, lookupIDSize)
	copy(out, magic)
	out[4] = byte(msgLookupID)
	copy(out[5:], id)
	return out
}

func writeRegisterAck(st status) []byte {
	out := make([]byte, registerAckSize)
	copy(out, magic)
	out[4] = byte(msgRegisterAck)
	out[5] = byte(st)
	return out
}

func writeLookupReply(st status) []byte {
	out := make([]byte, lookupReplySize)
	copy(out, magic)
	out[4] = byte(msgLookupReply)
	out[5] = byte(st)
	return out
}

func writeLookupReplyOK(token, tokenMac, fwdIP, fwdPort, hostKey []byte) []byte {
	size := lookupReplyOKSize
	if tokenMac != nil {
		size = lookupReplyOKMacSize
	}
	out := make([]byte, size)
	copy(out, magic)
	out[4] = byte(msgLookupReply)
	out[5] = byte(statusOK)
	copy(out[6:], token)
	off := 6 + tokenSize
	if tokenMac != nil {
		copy(out[off:], tokenMac)
		off += relayTokenMACSize
	}
	copy(out[off:], fwdIP)
	copy(out[off+4:], fwdPort)
	off += 6
	copy(out[off:], hostKey)
	return out
}

func writePairOffer(token, tokenMac, fwdIP, fwdPort []byte) []byte {
	size := pairOfferSize
	if tokenMac != nil {
		size = pairOfferMacSize
	}
	out := make([]byte, size)
	copy(out, magic)
	out[4] = byte(msgPairOffer)
	copy(out[5:], token)
	off := 5 + tokenSize
	if tokenMac != nil {
		copy(out[off:], tokenMac)
		off += relayTokenMACSize
	}
	copy(out[off:], fwdIP)
	copy(out[off+4:], fwdPort)
	return out
}

func writeBind(token, tokenMac []byte) []byte {
	size := bindSize
	if tokenMac != nil {
		size = bindMacSize
	}
	out := make([]byte, size)
	copy(out, magic)
	out[4] = byte(msgBind)
	copy(out[5:], token)
	if tokenMac != nil {
		copy(out[5+tokenSize:], tokenMac)
	}
	return out
}

func writePeerInfo(ip, port []byte) []byte {
	out := make([]byte, peerInfoSize)
	copy(out, magic)
	out[4] = byte(msgPeerInfo)
	copy(out[5:], ip)
	copy(out[9:], port)
	return out
}

func writePunch() []byte {
	out := make([]byte, punchSize)
	copy(out, magic)
	out[4] = byte(msgPunch)
	return out
}

func writeNatReply(cookie, ip, port []byte) []byte {
	out := make([]byte, natReplySize)
	copy(out, magic)
	out[4] = byte(msgNatReply)
	copy(out[5:], cookie)
	copy(out[9:], ip)
	copy(out[13:], port)
	return out
}
