#include "remoteflash/crypto.h"

#include <sodium.h>

#include <cstring>

#include "remoteflash/protocol.h"

namespace remoteflash {

namespace {

bool mixPassword(CryptoKey& key, std::string_view password) {
    if (password.empty() || password.size() > crypto_generichash_KEYBYTES_MAX)
        return false;
    CryptoKey mixed{};
    if (crypto_generichash(mixed.data(), mixed.size(), key.data(), key.size(),
                           reinterpret_cast<const unsigned char*>(password.data()), password.size()) != 0)
        return false;
    key = mixed;
    sodium_memzero(mixed.data(), mixed.size());
    return true;
}

bool mixPassword(SessionKeys& keys, std::string_view password) {
    return mixPassword(keys.rx, password) && mixPassword(keys.tx, password);
}

}  // namespace

bool cryptoInit() {
    static const bool ok = sodium_init() >= 0;
    return ok;
}

bool generateKeyPair(KeyPair& out) {
    if (!cryptoInit())
        return false;
    crypto_kx_keypair(out.publicKey.data(), out.secretKey.data());
    return true;
}

uint32_t cryptoRandomUniform(uint32_t upperBound) {
    if (!cryptoInit() || upperBound == 0)
        return 0;
    return randombytes_uniform(upperBound);
}

bool deriveClientSessionKeys(SessionKeys& out, const KeyPair& clientKeys, const CryptoKey& serverPublicKey,
                             std::string_view password) {
    if (!cryptoInit())
        return false;
    if (crypto_kx_client_session_keys(out.rx.data(), out.tx.data(), clientKeys.publicKey.data(),
                                      clientKeys.secretKey.data(), serverPublicKey.data()) != 0)
        return false;
    return mixPassword(out, password);
}

bool deriveServerSessionKeys(SessionKeys& out, const KeyPair& serverKeys, const CryptoKey& clientPublicKey,
                             std::string_view password) {
    if (!cryptoInit())
        return false;
    if (crypto_kx_server_session_keys(out.rx.data(), out.tx.data(), serverKeys.publicKey.data(),
                                      serverKeys.secretKey.data(), clientPublicKey.data()) != 0)
        return false;
    return mixPassword(out, password);
}

size_t encryptDatagram(std::span<uint8_t> out, std::span<const uint8_t> plain, const CryptoKey& key) {
    if (!cryptoInit() || plain.size() < kPacketHeaderSize || plain.size() + kAeadTagSize > out.size())
        return 0;
    std::array<uint8_t, crypto_aead_chacha20poly1305_ietf_NPUBBYTES> nonce{};
    std::memcpy(nonce.data(), plain.data(), kPacketHeaderSize);
    unsigned long long cipherLen = 0;
    if (crypto_aead_chacha20poly1305_ietf_encrypt(
            out.data() + kPacketHeaderSize, &cipherLen, plain.data() + kPacketHeaderSize,
            static_cast<unsigned long long>(plain.size() - kPacketHeaderSize), plain.data(), kPacketHeaderSize, nullptr,
            nonce.data(), key.data()) != 0)
        return 0;
    std::memcpy(out.data(), plain.data(), kPacketHeaderSize);
    return kPacketHeaderSize + static_cast<size_t>(cipherLen);
}

size_t decryptDatagram(std::span<uint8_t> out, std::span<const uint8_t> encrypted, const CryptoKey& key) {
    if (!cryptoInit() || encrypted.size() < kPacketHeaderSize + kAeadTagSize || encrypted.size() < kAeadTagSize ||
        encrypted.size() - kAeadTagSize > out.size())
        return 0;
    std::array<uint8_t, crypto_aead_chacha20poly1305_ietf_NPUBBYTES> nonce{};
    std::memcpy(nonce.data(), encrypted.data(), kPacketHeaderSize);
    unsigned long long plainLen = 0;
    if (crypto_aead_chacha20poly1305_ietf_decrypt(out.data() + kPacketHeaderSize, &plainLen, nullptr,
                                                  encrypted.data() + kPacketHeaderSize,
                                                  static_cast<unsigned long long>(encrypted.size() - kPacketHeaderSize),
                                                  encrypted.data(), kPacketHeaderSize, nonce.data(), key.data()) != 0)
        return 0;
    std::memcpy(out.data(), encrypted.data(), kPacketHeaderSize);
    return kPacketHeaderSize + static_cast<size_t>(plainLen);
}

bool generateIdentityKeyPair(uint8_t pk[kIdentityPublicKeySize], uint8_t sk[kIdentitySecretKeySize]) {
    if (!cryptoInit())
        return false;
    crypto_sign_keypair(pk, sk);
    return true;
}

bool identitySign(uint8_t sig[kIdentitySignatureSize], std::span<const uint8_t> msg,
                  const uint8_t sk[kIdentitySecretKeySize]) {
    if (!cryptoInit())
        return false;
    unsigned long long sigLen = 0;
    return crypto_sign_detached(sig, &sigLen, msg.data(), static_cast<unsigned long long>(msg.size()), sk) == 0 &&
           sigLen == kIdentitySignatureSize;
}

bool identityVerify(const uint8_t sig[kIdentitySignatureSize], std::span<const uint8_t> msg,
                    const uint8_t pk[kIdentityPublicKeySize]) {
    if (!cryptoInit())
        return false;
    return crypto_sign_verify_detached(sig, msg.data(), static_cast<unsigned long long>(msg.size()), pk) == 0;
}

}  // namespace remoteflash
