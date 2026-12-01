# TODO

## Android IME ordering on lossy connections

- Preserve the order of text edits across reliable messages. If a composition update arrives before the characters it replaces, its backspace can delete existing remote text. Verify with a delayed first message and a later IME correction, including when the first message is retransmitted.

## Service mode (phase 1-2 implemented, needs real-machine verification)

Goal: capture and input must work on the UAC prompt and on the lock screen,
where a plain user-session host is blind. The sign-in screen after logoff is
not covered: the control center that grants consent cannot run there, so that
needs an explicit persistent background agent (item 1 below).

Implemented:

- `remoteflash_service.exe` (SYSTEM, auto-start, SCM restart-on-crash) watches
  the active console session and launches `remoteflash_host.exe` inside it with
  a *duplicated SYSTEM token* whose `TokenSessionId` is set to that session
  (`CreateProcessAsUser`). A user token would not work: it does not exist at the
  logon screen and cannot open the secure desktop's input desktop.
- The host's stdin/stdout protocol is unchanged; the service is its parent. The
  service brokers it to the control center over the named pipe
  `\\.\pipe\remoteflash-service` (ACL: SYSTEM + Administrators + Interactive).
  The control center runs as a normal user and only the host is privileged;
  starting it requires consent: a non-elevated `start` is refused with
  `error elevation-required` and the control center relaunches itself with
  `--elevated-start` through UAC to re-send the command (one-shot helper, no
  window). Connections are also checked against the active console session, so
  RDP/background/FUS sessions are rejected and clients are dropped when the
  console moves; a rejected session reports why instead of falling back to a
  portable host. Commands are the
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
  fallback. Sharing follows the control center connection: the last control
  center to disconnect stops the host (quit, crash and logoff alike), so
  nothing runs behind the user's back. Lock screen and UAC prompts in a running
  session are therefore covered; the sign-in screen *after logoff* is not, and
  would need an explicit persistent-agent mode (product decision, not a side
  effect).

Still open:

1. Verification on a real machine: lock screen, UAC prompt, fast user
   switching, and the service/deploy path. Pre-login (after logoff) requires
   the persistent-agent mode above.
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
