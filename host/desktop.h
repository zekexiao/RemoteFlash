#pragma once

// Attaches the calling thread to the current input desktop (the Default
// desktop, or Winlogon for the lock/UAC/sign-in screen) when it is on a
// different one. A service-launched SYSTEM host is allowed to open the secure
// desktop; a per-user host keeps failing there exactly as before, which is why
// the return value is advisory rather than fatal.
//
// Desktop handles are per thread and per process; every thread that touches
// user32 (capture, input injection, cursor polling) has to call this itself.
// The throttled variant is cheap enough for the 2 ms housekeeping loop.
bool followInputDesktop();

// Uncached variant: call when the pipeline restarts, so a desktop switch is
// picked up before DuplicateOutput rather than up to a throttle interval later.
bool followInputDesktopNow();
