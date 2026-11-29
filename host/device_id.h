#pragma once

#include <string>

#include <cstdint>

std::string deviceIdPath();
std::string generateDeviceId();
bool persistDeviceId(const std::string& id);
std::string loadOrCreateDeviceId();

// Host long-term ed25519 identity, persisted next to the device id. The
// public half is registered at the master so clients can verify the
// handshake signature; losing the file means a fresh identity, which
// clients experience exactly like a reinstalled host.
bool loadOrCreateIdentityKey(uint8_t pk[32], uint8_t sk[64]);
