#pragma once

#include <QStringList>

#include <functional>

namespace remoteflash::elevation {

// True when this process runs with an elevated token. Service mode needs it:
// the service pipe is Administrators-only, because it can start a SYSTEM
// capture host and reveals the temporary password.
bool isElevated();

// The control center is a per-user singleton (QLockFile). An elevated relaunch
// has to acquire that lock while this process exits, so the old instance hands
// it over instead of racing the new one.
void setInstanceLockReleaser(std::function<void()> releaser);
void releaseInstanceLock();

// Starts this executable with the given arguments through the shell's "runas"
// verb. Returns false when the user cancels the UAC prompt or it fails.
bool relaunchElevated(const QStringList& arguments);

}  // namespace remoteflash::elevation
