#pragma once

// The v3 handshake's identity half, shared by both endpoints: the host signs
// its KeyReply with the ed25519 identity it registered at the master, and the
// client verifies that signature against the key it obtained from the master
// (or pinned earlier). Keeping transcript construction in one place means the
// two sides can never disagree about what was signed.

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

inline void signKeyReply(KeyReply& reply, const IdentityKey& identity) {
    if (!identity.valid)
        return;
    uint8_t transcript[kHandshakeTranscriptSize];
    buildHandshakeTranscript(transcript, reply);
    reply.hasSignature = identitySign(reply.signature.data(), {transcript, sizeof(transcript)}, identity.sk);
}

inline bool verifyKeyReply(const KeyReply& reply, const uint8_t expectedPk[kIdentityPublicKeySize]) {
    if (!reply.hasSignature)
        return false;
    uint8_t transcript[kHandshakeTranscriptSize];
    buildHandshakeTranscript(transcript, reply);
    return identityVerify(reply.signature.data(), {transcript, sizeof(transcript)}, expectedPk);
}

}  // namespace remoteflash
