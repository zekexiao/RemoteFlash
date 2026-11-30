# TODO

## Android IME ordering on lossy connections

- Preserve the order of text edits across reliable messages. If a composition update arrives before the characters it replaces, its backspace can delete existing remote text. Verify with a delayed first message and a later IME correction, including when the first message is retransmitted.

## Service mode (phase 1-2 implemented, needs real-machine verification)

Goal: capture and input must work on the UAC prompt, the lock screen, the
Ctrl+Alt+Del screen, and before any user logs in. A plain user-session host is
blind to all of those.

Implemented:

- `remoteflash_service.exe` (SYSTEM, auto-start, SCM restart-on-crash) watches
  the active console session and launches `remoteflash_host.exe` inside it with
  a *duplicated SYSTEM token* whose `TokenSessionId` is set to that session
  (`CreateProcessAsUser`). A user token would not work: it does not exist at the
  logon screen and cannot open the secure desktop's input desktop.
- The host's stdin/stdout protocol is unchanged; the service is its parent. The
  service brokers it to the control center over the named pipe
  `\\.\pipe\remoteflash-service` (ACL: SYSTEM + Administrators only; the pipe can
  start a SYSTEM capture host and reveals the temporary password, so standard
  users are excluded and the control center must run elevated for service mode). Commands are the
  same `rotate` / `permanent` / `tempmode` lines; `start ...` carries the host
  configuration. Host output is relayed verbatim plus `@event service ...`
  lifecycle events, and a newly connected control center gets a log ring plus
  the last `@event` values as a snapshot.
- `--state-dir` moves device.id, identity.key, password.dat and logs to
  `C:\ProgramData\remoteflash` with a SYSTEM+Administrators-only DACL.
  `remoteflash_service.exe --install` migrates the installing user's files and
  the permanent password is stored there machine-DPAPI-protected.
- Desktop following: the capture thread and the network thread call
  `OpenInputDesktop` + `SetThreadDesktop` (throttled) before capture restarts,
  input injection and cursor polling, so lock/UAC desktops are followed.
- The control center detects the service (`WaitNamedPipe`) and switches
  `HostProcess` into service mode; the portable QProcess path remains the
  fallback. The service keeps the host running when the control center exits
  (that is what makes logon-screen control possible); `stop` is explicit.

Still open:

1. Verification on a real machine: sign-in screen, lock screen, UAC prompt,
   fast user switching, and a client connecting before any user logs in.
2. Ctrl+Alt+Del injection: needs a client-side trigger (the client OS eats the
   local Ctrl+Alt+Del), a pipe `sas` command and `SendSAS(FALSE)` from the
   service, plus a `SoftwareSASGeneration` policy set at install time.
3. Session-switch continuity: the host is relaunched on logon/logoff, so the
   remote session drops. With the default `after-use` rotation the temporary
   password has already burned; a short-lived reconnect ticket (protocol change
   across all endpoints) is needed for seamless reconnects.
4. The host still uses a fixed `monitorRect` captured at startup; a mode change
   or desktop switch can leave input mapping stale. Refresh it from the capture
   format when the pipeline restarts.
5. Multi-viewer: the single-ClientState model in host_network.cpp is the next
   structural ceiling.
6. File transfer as SYSTEM: the receiver impersonates the console user and
   resolves that user's Downloads (so SYSTEM cannot be lured through a
   junction), but it should also be verified with two real accounts.
7. RDP sessions are out of scope: `WTSGetActiveConsoleSessionId` tracks the
   physical console only.

Security review points: the pipe ACL, per-message validation in the service,
the ProgramData DACL and the machine-DPAPI permanent password.
