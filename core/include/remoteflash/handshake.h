#pragma once

// The v4 handshake's identity half, shared by both endpoints: the host signs
// its KeyReply with the ed25519 identity it registered at the master, and the
// client verifies that signature against the key it obtained from the master
// (or pinned earlier). Keeping transcript construction in one place means the
// two sides can never disagree about what was signed.
//
// The transcript covers the client's Hello key as well as the KEM ciphertext,
// so a KeyReply replayed from another handshake never verifies: the attacker
// would have to find a ciphertext that matches this Hello, which is exactly
// what the KEM makes hard.

#include "remoteflash/crypto.h"
#include "remoteflash/protocol.h"

namespace remoteflash {

// Long-term ed25519 identity. The host owns the secret; clients only ever hold
// the public half. `valid` is false when key generation failed, in which case
// no signature is produced and clients that know the key reject the reply.
struct IdentityKey {
    uint8_t pk[kIdentityPublicKeySize] = {};
    uint8_t sk[kIdentitySecretKeySize] = {};
    bool valid = false;
};

inline void signKeyReply(KeyReply& reply, const HandshakePublicKey& clientKey, const IdentityKey& identity) {
    if (!identity.valid)
        return;
    uint8_t transcript[kHandshakeTranscriptSize];
    buildHandshakeTranscript(transcript, clientKey, reply);
    reply.hasSignature = identitySign(reply.signature.data(), {transcript, sizeof(transcript)}, identity.sk);
}

inline bool verifyKeyReply(const KeyReply& reply, const HandshakePublicKey& clientKey,
                           const uint8_t expectedPk[kIdentityPublicKeySize]) {
    if (!reply.hasSignature)
        return false;
    uint8_t transcript[kHandshakeTranscriptSize];
    buildHandshakeTranscript(transcript, clientKey, reply);
    return identityVerify(reply.signature.data(), {transcript, sizeof(transcript)}, expectedPk);
}

}  // namespace remoteflash
