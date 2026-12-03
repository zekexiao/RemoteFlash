package main

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/binary"
	"testing"
	"time"
)

func testHostKey() []byte {
	key := make([]byte, identityKeySize)
	for i := range key {
		key[i] = byte(i)
	}
	return key
}

func buildCert(t *testing.T, id string, hostKey []byte, tenant []byte, priv ed25519.PrivateKey) []byte {
	t.Helper()
	now := nowSec()
	out := make([]byte, deviceCertSize)
	out[0] = deviceCertType
	copy(out[1:], id)
	copy(out[1+idSize:], hostKey)
	copy(out[1+idSize+identityKeySize:], tenant)
	off := 1 + idSize + identityKeySize + 16
	putLe64(out[off:], now)
	putLe64(out[off+8:], now+3600)
	putLe16(out[off+16:], 30)
	sig := ed25519.Sign(priv, out[:deviceCertSignedSize])
	copy(out[deviceCertSignedSize:], sig)
	return out
}

func buildTicket(t *testing.T, id string, tenant []byte, priv ed25519.PrivateKey) []byte {
	t.Helper()
	now := nowSec()
	out := make([]byte, sessionTicketSize)
	out[0] = sessionTicketType
	copy(out[1:], id)
	copy(out[1+idSize+16:], tenant)
	off := 1 + idSize + 32
	putLe64(out[off:], now)
	putLe64(out[off+8:], now+600)
	putLe16(out[off+16:], 30)
	copy(out[off+22:], []byte("0123456789abcdef"))
	sig := ed25519.Sign(priv, out[:sessionTicketSignedSize])
	copy(out[sessionTicketSignedSize:], sig)
	return out
}

func TestWireSizes(t *testing.T) {
	cases := []struct {
		name string
		got  int
		want int
	}{
		{"register", registerSize, 46},
		{"lookup", lookupIDSize, 14},
		{"registerAck", registerAckSize, 6},
		{"lookupReplyOk", lookupReplyOKSize, 60},
		{"lookupReplyOkMac", lookupReplyOKMacSize, 92},
		{"pairOffer", pairOfferSize, 27},
		{"pairOfferMac", pairOfferMacSize, 59},
		{"bind", bindSize, 21},
		{"bindMac", bindMacSize, 53},
		{"forwarderHello", forwarderHelloSize, 51},
		{"deviceCert", deviceCertSize, 140},
		{"sessionTicket", sessionTicketSize, 144},
		{"natReply", natReplySize, 15},
	}
	for _, c := range cases {
		if c.got != c.want {
			t.Fatalf("%s = %d, want %d", c.name, c.got, c.want)
		}
	}
}

func TestAccessKeyAuth(t *testing.T) {
	key := testHostKey()
	base := writeRegister("123456789", key)
	msg := appendAccessKeyAuth(base, len(base), "deployment-secret", nowSec())
	if len(msg) != registerSize+authHeaderSize+accessKeyNonceSize+accessKeyMACSize {
		t.Fatalf("auth size = %d", len(msg))
	}
	info, ok := verifyAuth(msg, registerSize, "deployment-secret", nil)
	if !ok || info.mode != authAccessKey {
		t.Fatalf("valid access key rejected")
	}
	if _, ok := verifyAuth(msg, registerSize, "wrong", nil); ok {
		t.Fatalf("wrong access key accepted")
	}
	msg[20] ^= 1
	if _, ok := verifyAuth(msg, registerSize, "deployment-secret", nil); ok {
		t.Fatalf("tampered access key message accepted")
	}
	old := appendAccessKeyAuth(base, len(base), "deployment-secret", nowSec()-authTimestampSkewSec-10)
	if _, ok := verifyAuth(old, registerSize, "deployment-secret", nil); ok {
		t.Fatalf("stale access key message accepted")
	}
}

func TestAccountAuth(t *testing.T) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	key := testHostKey()
	tenant := make([]byte, 16)
	for i := range tenant {
		tenant[i] = byte(100 + i)
	}
	cert := buildCert(t, "123456789", key, tenant, priv)
	base := writeRegister("123456789", key)
	msg := appendAccountAuth(base, len(base), cert)
	info, ok := verifyAuth(msg, registerSize, "", pub)
	if !ok || info.mode != authAccount {
		t.Fatalf("valid certificate rejected")
	}
	decoded, ok := decodeDeviceCert(info.payload)
	if !ok || decoded.deviceID != "123456789" || decoded.maxBitrate != 30 {
		t.Fatalf("certificate decode failed: %+v", decoded)
	}
	msg[registerSize+authHeaderSize+10] ^= 1
	if _, ok := verifyAuth(msg, registerSize, "", pub); ok {
		t.Fatalf("tampered certificate accepted")
	}

	ticket := buildTicket(t, "123456789", tenant, priv)
	lookup := writeLookupID("123456789")
	msg = appendAccountAuth(lookup, len(lookup), ticket)
	info, ok = verifyAuth(msg, lookupIDSize, "", pub)
	if !ok {
		t.Fatalf("valid ticket rejected")
	}
	decodedTicket, ok := decodeSessionTicket(info.payload)
	if !ok || decodedTicket.deviceID != "123456789" || decodedTicket.maxBitrate != 30 {
		t.Fatalf("ticket decode failed: %+v", decodedTicket)
	}
	if _, ok := decodeDeviceCert(ticket); ok {
		t.Fatalf("ticket accepted as certificate")
	}
	if _, ok := decodeSessionTicket(cert); ok {
		t.Fatalf("certificate accepted as ticket")
	}
}

func TestTokenAndForwarderHelloMAC(t *testing.T) {
	token := make([]byte, tokenSize)
	copy(token, []byte("0123456789abcdef"))
	mac := tokenMAC(token, "secret")
	if !verifyTokenMAC(token, mac, "secret") {
		t.Fatalf("token mac rejected")
	}
	if verifyTokenMAC(token, mac, "other") {
		t.Fatalf("token mac accepted with wrong secret")
	}

	hello := make([]byte, forwarderHelloSize)
	copy(hello, magic)
	hello[4] = byte(msgForwarderHello)
	binary.BigEndian.PutUint16(hello[5:], 47811)
	copy(hello[7:], []byte{203, 0, 113, 9})
	putLe64(hello[forwarderHelloTS:], uint64(time.Now().Unix()))
	copy(hello[forwarderHelloMACOff:], forwarderHelloMAC(hello, "forwarder"))
	if !verifyForwarderHello(hello, "forwarder") {
		t.Fatalf("forwarder hello rejected")
	}
	hello[7] ^= 1
	if verifyForwarderHello(hello, "forwarder") {
		t.Fatalf("tampered forwarder hello accepted")
	}
}

func TestLookupReplyLayout(t *testing.T) {
	token := make([]byte, tokenSize)
	mac := make([]byte, relayTokenMACSize)
	ip := []byte{203, 0, 113, 7}
	port := []byte{0xB8, 0x23}
	host := testHostKey()
	reply := writeLookupReplyOK(token, mac, ip, port, host)
	if len(reply) != lookupReplyOKMacSize {
		t.Fatalf("reply size = %d", len(reply))
	}
	if reply[5] != byte(statusOK) {
		t.Fatalf("status = %d", reply[5])
	}
	if reply[6+tokenSize+relayTokenMACSize+4] != 0xB8 {
		t.Fatalf("forwarder port offset mismatch")
	}
	legacy := writeLookupReplyOK(token, nil, ip, port, host)
	if len(legacy) != lookupReplyOKSize {
		t.Fatalf("legacy reply size = %d", len(legacy))
	}
}
