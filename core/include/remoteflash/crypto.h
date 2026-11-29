#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace remoteflash {

inline constexpr size_t kCryptoKeySize = 32;
inline constexpr size_t kCryptoPublicKeySize = 32;

using CryptoKey = std::array<uint8_t, kCryptoKeySize>;

struct KeyPair {
    CryptoKey publicKey{};
    CryptoKey secretKey{};
};

// rx decrypts packets from the peer, tx encrypts packets to the peer.
struct SessionKeys {
    CryptoKey rx{};
    CryptoKey tx{};
};

bool cryptoInit();
bool generateKeyPair(KeyPair& out);
uint32_t cryptoRandomUniform(uint32_t upperBound);

bool deriveClientSessionKeys(SessionKeys& out, const KeyPair& clientKeys, const CryptoKey& serverPublicKey,
                             std::string_view password);
bool deriveServerSessionKeys(SessionKeys& out, const KeyPair& serverKeys, const CryptoKey& clientPublicKey,
                             std::string_view password);

// Host long-term identity (ed25519). The secret key never leaves the host;
// the public key is registered with the master alongside the device id and
// reaches clients through LookupReply. The host signs its handshake key
// exchange with it, which closes the MITM hole the plaintext Hello/KeyReply
// exchange otherwise has against anyone in a position to relay or inject
// traffic (forwarder, network attacker) - only registration-time key swaps
// by the master itself remain, which client-side key pinning detects.
inline constexpr size_t kIdentityPublicKeySize = 32;   // crypto_sign_PUBLICKEYBYTES
inline constexpr size_t kIdentitySecretKeySize = 64;   // crypto_sign_SECRETKEYBYTES
inline constexpr size_t kIdentitySignatureSize = 64;   // crypto_sign_BYTES

bool generateIdentityKeyPair(uint8_t pk[kIdentityPublicKeySize], uint8_t sk[kIdentitySecretKeySize]);
bool identitySign(uint8_t sig[kIdentitySignatureSize], std::span<const uint8_t> msg,
                  const uint8_t sk[kIdentitySecretKeySize]);
bool identityVerify(const uint8_t sig[kIdentitySignatureSize], std::span<const uint8_t> msg,
                    const uint8_t pk[kIdentityPublicKeySize]);

// Encrypts/decrypts a whole datagram. The 12-byte packet header stays
// plaintext, is the AEAD associated data, and is also the nonce. Including
// the channel byte avoids nonce reuse across the independent per-channel
// sequence spaces. Both return the output size, or 0 on failure.
size_t encryptDatagram(std::span<uint8_t> out, std::span<const uint8_t> plain, const CryptoKey& key);
size_t decryptDatagram(std::span<uint8_t> out, std::span<const uint8_t> encrypted, const CryptoKey& key);

}  // namespace remoteflash
