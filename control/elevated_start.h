#pragma once

// Elevated one-shot helper: `remoteflash.exe --elevated-start`.
//
// The control center runs unprivileged; the service refuses to launch its
// SYSTEM host for a non-elevated client. The normal instance therefore starts
// this helper through UAC, the helper re-sends the persisted host
// configuration, and the service accepts the launch because this process is
// elevated. It shows no window and exits as soon as the service answered.
int runElevatedStart();
