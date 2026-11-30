# TODO

## Android IME ordering on lossy connections

- Preserve the order of text edits across reliable messages. If a composition update arrives before the characters it replaces, its backspace can delete existing remote text. Verify with a delayed first message and a later IME correction, including when the first message is retransmitted.

## Service-ization: secure desktop / pre-login control (approved design, not started)

Goal: capture and input must work on the UAC prompt, the lock screen, the
Ctrl+Alt+Del screen, and before any user logs in. Today `remoteflash_host.exe`
is a plain user-session process, so all of those are blind spots.

Architecture (RustDesk/AnyDesk model):

- New `remoteflash_service.exe`: a Windows service running as SYSTEM.
  It watches session changes (`WTSGetActiveConsoleSessionId`), launches and
  supervises `remoteflash_host.exe` inside the active user session with
  `CreateProcessAsUser` (duplicated user token), and brokers the control
  channel: the control center and the host both connect to the service over a
  named pipe (strict ACLs!) instead of today's stdin/stdout parenting.
- Secure desktop: on desktop-switch notifications the host calls
  `OpenInputDesktop` + `SetThreadDesktop` (a service-launched process has the
  rights) so capture and input injection follow the active desktop.
  Ctrl+Alt+Del needs `SendSAS` from the service.
- Installer: Inno script registers the service. State files that live in
  `%APPDATA%/remoteflash` today (device.id, identity.key, password.dat) must
  move to a shared location (ProgramData) with a careful migration - this is
  the riskiest data-facing part.
- Multi-viewer note: the single-ClientState model in host_network.cpp is the
  next structural ceiling after this; revisit when the service lands.

Phases (do them separately):

1. Service + in-session launch/supervision. Solves pre-login control and most
   of the UAC black-screen pain without any secure-desktop work.
2. Secure-desktop capture/input switching.
3. SAS injection (Ctrl+Alt+Del).

Verification constraint: phases 2-3 cannot be automated - they need interactive
testing on a real machine (UAC prompt, lock screen, sign-in screen).

Security: a SYSTEM service widens the attack surface; the named pipe ACLs and
the broker message validation are the critical review points.