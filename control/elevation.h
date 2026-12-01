#pragma once

#include <QStringList>

namespace remoteflash::elevation {

// True when this process runs with an elevated (Administrators) token. The
// control center normally runs unprivileged; starting the SYSTEM host needs a
// one-shot elevated helper, which the service checks for.
bool isElevated();

// Starts this executable with the given arguments through the shell's "runas"
// verb. Returns false when the user cancels the UAC prompt or it fails.
bool runElevated(const QStringList& arguments);

}  // namespace remoteflash::elevation
