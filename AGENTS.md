# remoteflash

LAN remote desktop: Qt 6 + C++20, custom UDP protocol, hardware encode/decode.

## Relay infrastructure: remoteflash_master + remoteflash_forwarder

The rendezvous/relay infrastructure splits into two independent programs sharing a kernel (`relay/common.{h,cpp}`, libuv glue; both link `remoteflash_relay_common`):

- `remoteflash_master` (UDP 47810, the address users configure as "relay"): discovery only. Host registry, forwarder liveness (fed by `ForwarderHello` heartbeats every 5 s, TTL 20 s), pairing coordination. On lookup it mints a 128-bit token, replies `LookupReply{token, forwarder, host identity key}` to the client and pushes `PairOffer{token, forwarder}` to the host (the registration heartbeats keep the host NAT mapping open for this push). No video traffic ever touches it. A second socket at port+2 (47812, `kNatProbePortOffset` - not +1, which is the forwarder default) answers NAT behavior probes; see "NAT type probing" below.
- `remoteflash_forwarder` (UDP 47811, `--master host` required): pure data plane. Learns pairings from `Bind{token}` datagrams - first two endpoints presenting the same token get paired, then non-control datagrams flow verbatim both ways. Bindings expire after 90 s idle. Run N of them; master round-robins. `--advertise-ip` for 1:1 NAT deployments.

Endpoints send `Bind` every 1-2 s while the session uses the forwarder (cheap insurance against forwarder restarts). Everything else - hole punching, direct upgrade, force-relay - is unchanged: the forwarder endpoint simply replaces what used to be "the relay endpoint" in client/host data-plane logic. If no forwarder is registered the lookup fails with `NoForwarder` and the client retries.

Relay hardening (2026): pairing slots track per-side activity; a slot silent for 15 s may be taken over by a new endpoint presenting the same token, which is how relayed sessions survive NAT remappings instead of dying for 90 s (`slot replaced ... after peer silence` in the forwarder log). Both servers rate-limit per source IP: master caps control datagrams (60/s per IP, far above the ~0.6/s legitimate maximum), forwarder caps new-binding creation (20 per 10 s per IP) since random-token floods are the one way to fill the binding table. Forwarder buffer discipline matters: the ForwarderHello wire size is 51 bytes with timestamp+HMAC - a 16-byte stack buffer there used to smash the stack, which Linux survived by layout luck and Windows /GS crashes on.

## Forwarder registration authentication

Forwarder hellos carry a unix timestamp + HMAC-SHA256 (libsodium) over the hello body, keyed with a shared deployment secret: master `--forwarder-secret`, forwarder `--master-secret`. Open mode (no secret configured on the master) accepts everything. Replay window ±300 s. Without this, anyone who can reach a public master could insert their server into the forwarding pool - they could not decrypt (end-to-end), but they would see traffic metadata and could deny service. Note host/client rendezvous registration is still open by design (device ids are the identity); a private-deployment access gate for endpoints would be a separate feature.

## Docker deployment (relay infrastructure)

`relay/Dockerfile` builds both server binaries in one small Debian image (system libuv, no vcpkg/Qt/FFmpeg/libsodium - the relay only needs the header-only protocol, so the top-level CMake gates `add_subdirectory(core)` on host/client/tests being enabled). Build context is the repo root; `.dockerignore` excludes `build/`.

`docker-compose.yml` runs master + two forwarders. Networking caveat that matters: containers cannot know their public address, so forwarders must advertise it - `REMOTEFLASH_PUBLIC_IP` env var (defaults to 127.0.0.1 for same-machine tests) via `--advertise-ip`, and `--advertise-port` when the published port differs from the internal listen port. Forwarders register with the master by DNS name `master` over the compose network. The master publishes both 47810 (discovery) and 47812 (NAT probe); the second forwarder had to move its public port to 47813 because 47812 is now the probe port. Verified end-to-end from Windows endpoints (105 fps through the containerized forwarder, round-robin across both forwarders confirmed).

## Multi-session model

Three binaries, three roles: `remoteflash` (control center: sidebar, settings, devices, share-backend management; no video pipeline at all), `remoteflash_client` (pure session process, one per connection, window lifetime is session lifetime), `remoteflash_host` (share backend). The control center is a per-user singleton (QLockFile + same-user QLocalServer activation handoff); later launches activate the existing window and forward any connection CLI arguments to it. `remoteflash_client` must not become a singleton because concurrent sessions are the multi-connection model. The control center spawns `remoteflash_client.exe` via `SessionLauncher` (QProcess + win32 window lookup for raise/close; `SetForegroundWindow` works because the control center is foreground when clicked). Both child kinds are assigned to one kill-on-close job (`shared/child_job.h`), so host and session processes die even when the control center is force-killed. HostProcess additionally supervises a wanted host: unexpected exits restart it with 1/2/4/8/16/30 s backoff (reset after 60 s stable), `quit` over stdin is the graceful stop, and changed settings restart it through `applyConfig`. QML modules are split: `remoteflash` (client) vs `remoteflashmain` (control center) because two modules in one output directory cannot share a URI. Shared styling (Geist palette singleton, GeistButton/GeistField/NavItem/FieldLabel/StatusDot/CopyLink) lives in shared/qml/. qmlcache cannot emit output paths outside a module's source tree, so each target copies the files into its own build directory at configure time and compiles the copies with NO_CACHEGEN (they are tiny); each exe compiles its own copy under its own URI, so source reuse is total. Geist.qml is a singleton (QT_QML_SINGLETON_TYPE). The control center views are split into files: HomePage (shell+data wiring), Sidebar, HomeView, DevicesView, SettingsView. CLI parsing is shared in shared/connect_args.h (remoteflashcli::addConnectOptions/connectArgsFrom). All exes sit in one directory (build/win-release/bin); distribution is that folder after windeployqt.

## GUI structure

The control center is a sidebar-navigation app (`control/qml/Main.qml` with `control/qml/HomePage.qml`): a `page` property ("home"/"devices"/"settings") switches the content area. Devices and their connection history live in `control/device_model.h` (QML_ELEMENT `DeviceModel`), persisted as JSON via `QStandardPaths::AppDataLocation` — note this resolves to `%APPDATA%/remoteflash/remoteflash/` because both organization and application name are "remoteflash". PowerShell here-string python scripts handle raw Chinese fine, but never mix raw non-ASCII text with `\\uXXXX` escapes and `.encode().decode('unicode_escape')` — the escape decoding mangles UTF-8 multibyte characters into latin-1 mojibake.

## Process glue and credential hardening (2026)

- Host stdout carries `@event password/device-id/relay/state` lines for the control center; they are stdout-only and never written to log files. The temporary password appears only in `consoleOnly` plus its event, so `%APPDATA%/remoteflash/logs` never contains it.
- Session passwords never appear on a child command line: SessionLauncher passes `--password-stdin`, writes one line, then closes stdin. Permanent passwords are DPAPI-protected in QSettings/devices.json (`dpapi:` prefix; legacy plaintext decrypts transparently and is rewritten on save).
- Session processes emit `@event connected` once encryption/RTT is live. The control center defers `DeviceModel.touch` until that event (failed launches do not create history), reports `launchFailed`, and `sessionEnded` records duration into the parallel durations array shown as ` · N 分钟`.
- The host supervision logic lives in control/host_process: unexpected exit restart backoff, graceful `quit` + 2 s kill fallback, and applyConfig restart. applyConfig comparison ignores the permanent password because it is live-updated over stdin.

## NAT hole punching

Relay pairing is only the rendezvous: `tf_relay` sends `PeerInfo` (magic `TFR1`, type 4) with each peer public endpoint to the other side. The client then dual-sends its hellos (relayed + direct at the host public endpoint, 500 ms cadence for 15 s), and the host sends tiny punch datagrams (`TFR1` type 5) towards the client public endpoint for 10 s — required because the host otherwise never sends first, so its NAT would drop inbound direct traffic. Hello processing on the host prefers direct-sourced hellos over relayed ones so the endpoint cannot flap back and forth during the transition; even after encryption is up via the relay, any AEAD-valid datagram arriving on the direct path upgrades the session endpoint (`upgraded to direct P2P path`), which is safe because only the real host can produce valid ciphertext. Symmetric NATs where the punch never lands simply stay on the relay silently. On loopback the punch always succeeds, which makes the upgrade path testable with the standard three-process loopback setup but says nothing about real NAT behaviour — that still needs two machines behind separate NATs.

Forced relay mode (`--force-relay` on both sides, or the settings-dialog checkbox) disables the direct path entirely: the client starts in relay lookup immediately, ignores PeerInfo, and never upgrades; the host ignores PeerInfo and drops every datagram not sourced from the relay endpoint, so no direct path can form even if the peer punches. Forcing requires a configured relay on both sides. Use it when the peer IP must stay hidden or when testing the relay path itself.

## NAT type probing and punch strategy (2026)

Endpoints classify their own NAT once at startup (core/include/remoteflash/nat_probe.h, driven from the session socket itself so the tested mapping is the session's own). The master answers `NatProbe` from both its main socket and the port+2 socket: comparing the two observed endpoints detects endpoint-dependent mapping (symmetric NAT), and a copy of the main-port reply deliberately sourced from the secondary socket tests endpoint-independent filtering (full cone). Verdicts: full-cone / restricted-cone / symmetric / unknown. Unknown covers both blocked UDP and pre-probe masters, so mixed-version deployments degrade exactly to old behavior. Only the symmetric verdict changes behavior, and the matrix is subtle:

- Punching is hopeless only when BOTH sides are symmetric. The client reports its verdict in Hello (`kHelloHasNatType`); the host skips punch datagrams only in that combination. Everywhere else punch traffic is cheap insurance.
- A symmetric client can still be reached: its outbound direct hellos create the mapping, the host's cone NAT just needs the punch-opened pinhole. Neither side skips anything.
- A symmetric host breaks the master-observed endpoint, but the client adopts the Punch datagram's SOURCE as the direct endpoint (same IP required) - that source is the fresh host-to-client mapping, the only one that works. This makes symmetric-host x cone-client traversable, so the host must keep punching even when symmetric.

## Host identity keys and handshake signatures (2026)

Hosts hold a persistent ed25519 identity (`%APPDATA%/remoteflash/identity.key`, created on first run next to device.id). Registration carries the public key (Register v2), the master stores it per device id and hands it to clients in LookupReply v2. The host signs every KeyReply over the 65-byte handshake transcript (server X25519 key || client X25519 key || protocol version); clients in id mode REQUIRE a valid signature whenever either the master supplied a key or a TOFU pin exists - this closes the real hole that the plaintext Hello/KeyReply exchange had against anyone positioned on the relay path (forwarder, network injector), including a zero-key/v1 downgrade when a pin exists. Clients pin the key TOFU-style per device id in `%APPDATA%/remoteflash/known_hosts` (Android: `known_hosts` in the app files dir, passed through `rf_set_state_dir`); a changed key refuses the connection with a loud log (reinstalled host or compromised key supply - delete the pin line to reset). Direct `--host` mode has no key supply and stays unverified. Remaining gap by design: the rendezvous messages themselves are unsigned, so a network attacker who consistently wins the injection race can substitute a wrong key for first-seed MITM (TOFU trusts the first key seen). Closing that needs master-signed control messages / server key pinning, which is the deliberate next step. Endpoints must be upgraded together: the versioned Hello/KeyReply wire format is incompatible with pre-v2 peers.

## Layout

- `core/` - `remoteflash_core` static library, no Qt: wire format, packetizer, reassembler, crypto, mailbox, clock, `uv_socket` (the shared libuv transport both endpoints run on).
- `host/` - `remoteflash_host` (controlled side, Windows): DXGI Desktop Duplication -> D3D11 video processor (BGRA->NV12) -> FFmpeg AMF/NVENC -> encrypted UDP. Organized by concern: `main.cpp` (capture/encode orchestration), `host_network` (network thread, SendStore, ClientState), `input_inject`, `cursor_shape`, `clipboard_sync`, `file_receiver`, `device_id`, `utf8_conv`, `shared_state.h` (cross-thread session config atomics).
- `client/` - `remoteflash_client` session process (Qt Quick): encrypted UDP -> reassembly -> FFmpeg D3D11VA -> `QQuickRhiItem` renderer (zero-copy, decoder shares Qt's D3D11 device). Split into the public API (`stream_client.cpp`), the networking core (`stream_net.cpp`) and the decode pipeline (`stream_decode.cpp`).
- `control/` - `remoteflash` control center (Qt Quick): sidebar dashboard for connecting to other machines and sharing this one. No video pipeline at all; the sharing backend owns a `remoteflash_host.exe` child process rather than embedding capture/encoding in the GUI.
- `shared/` - GUI-shared resources: `connect_args.h` (the command-line contract between control center and session process) and `qml/` (the Geist component set, compiled into both QML modules).
- `relay/` - `remoteflash_master` + `remoteflash_forwarder` (Linux/Docker).
- `tests/` - `remoteflash_tests`, plain executable run by CTest.

## Build (Windows)

Needs VS 2026 (MSVC), Ninja, Qt 6.10.3 `msvc2022_64` at `C:\Qt` with the `qtshadertools` module, and `VCPKG_ROOT` set.
FFmpeg and libsodium come from the vcpkg manifest (`vcpkg.json`); the first configure builds them.

```powershell
.\dobuild.bat
if ($LASTEXITCODE -ne 0) { Get-Content build_log.txt; exit $LASTEXITCODE }
```

`dobuild.bat` loads the MSVC environment, builds the `win-release` preset, and runs CTest; all output is saved to `build_log.txt`. Run `cmake --preset win-release` first only when the build tree does not exist yet.

The Qt path is hardcoded in `CMakePresets.json`.

## Run

```powershell
.\build\win-release\bin\remoteflash.exe
```

This opens the control-center dashboard. The home page starts/stops a `remoteflash_host.exe` child process, shows its temporary password (hide/reveal, copy, manual refresh), a permanent-password editor, local IPv4 addresses, status, and newest-first log; the same page connects to targets (device id or address) with either password kind. Closing the dashboard hides it to the tray; quitting it terminates the child host and session processes through the kill-on-close job.

Direct-connect session mode is `remoteflash_client.exe`; without a valid password it prints help and exits:

```powershell
.\build\win-release\bin\remoteflash_client.exe --host 127.0.0.1 --password abc123
# or, avoiding the password on the command line:
.\build\win-release\bin\remoteflash_client.exe --host 127.0.0.1 --password-stdin
```

The console host remains useful for debugging or non-GUI setups:

```powershell
.\build\win-release\bin\remoteflash_host.exe --fps 144 --bitrate 30 [--codec hevc|h264] [--monitor N] [--port N] [--password xxxxxx] [--permanent-password pw] [--temp-password-mode after-use|daily] [--no-adaptive]
```

The host prints its persisted temporary password at startup (`access password: xxxxxx`) with `log::consoleOnly` - stdout only, never the log file - and emits it as `@event password <value>` for the control center. With adaptive control enabled (the default), `--bitrate` and `--fps` are caps: streaming starts at no more than 8 Mbps and probes upward. Use `--no-adaptive` for the old fixed-rate behavior.
Clients must be given a unicast host address explicitly; LAN broadcast auto-discovery was removed.
Both print stats once a second. Qt warnings only reach a redirected stderr with `QT_FORCE_STDERR_LOGGING=1`. The client post-build step copies `remoteflash_host.exe` beside `remoteflash_client.exe` and runs `windeployqt`, so the client output directory is the portable layout.

## Verification

- Run `ctest --preset win-release` after touching `core/`.
- For host/client changes, run both on loopback and check the client stats line (printed to stdout once per second), then look at the client window: the stats count frames even when nothing is drawn. For unified-UI changes, start sharing from the dashboard, confirm that the password is parsed into the UI, then connect a second `remoteflash_client.exe` instance with `--host 127.0.0.1 --password <pw>`. NOTE: do not set QT_QPA_PLATFORM=minimal for these tests - it breaks the client in non-obvious ways; the default platform works fine even in scripted runs.
- A loopback test mirrors the screen into itself; open any continuously animating window to get a steady update rate.
- Test loss recovery with `REMOTEFLASH_DROP_PERCENT=5` in the client environment. Loopback must have zero retransmits when the drop hook is unset.
- M4 loopback smoke: the adaptive target should climb from 8 Mbps toward the `--bitrate` cap within roughly 15-20 seconds of clean traffic. With `REMOTEFLASH_DROP_PERCENT=5`, latency should stay low and the target must not collapse merely because repairable loss exists.

## Protocol and crypto notes

- All datagrams have a plaintext 12-byte packet header. After pairing, everything after that header is ChaCha20-Poly1305 ciphertext plus a 16-byte tag.
- The header is both the AEAD additional data and the 12-byte nonce. Using the whole header (not only `packet_seq`) prevents nonce reuse across the independent control/video sequence spaces.
- Handshake stays inside the control channel: the client Hello carries an X25519 public key and `kProtocolVersion` (currently 3); the host replies with plaintext KeyReply containing a fresh per-handshake ephemeral host public key, an echo of the client key, and the version byte (signed transcripts cover all 65 bytes). Only those two messages are plaintext. A missing/mismatched hello version gets no key derivation; a mismatched flagged hello gets an unsigned zero-key KeyReply so the peer can diagnose the version mismatch. v3 is a clean cut: the Hello is fixed-length, the infrastructure magic is `TFR3`, and the same encrypted session records ride UDP datagrams or TCP length-framed records (u16 length, 1..1400, `record_framing.h`). See `PROTOCOL-v3.md` and `PROTOCOL-v3-implementation.md`.
- The host accepts plaintext hellos in the `kPlaintextHelloSize`..+3 range (codec caps, NAT type, version are the optional bytes); exact per-flag length is still enforced by the parser. Password guessing is limited per source IP by `AuthLimiter`: each pending handshake admits three decrypt failures, repeated failures block handshakes with exponential backoff capped at 30 s, and success clears the source.
- Session keys use libsodium `crypto_kx_client/server_session_keys`, then are mixed with the password using keyed `crypto_generichash`. A wrong password therefore produces undecryptable traffic and never connects. Rendezvous-mode handshake signatures provide MITM protection as described above; the 6-char temporary password has about 30 bits of entropy but rotates after every use, and the permanent password is user-chosen.
- Inbound encrypted control/video traffic passes a 64-packet sliding replay window per channel. This is especially important for input injection.
- If encrypted traffic cannot be authenticated for four seconds (for example after a host restart), the client generates a fresh X25519 key pair and restarts the plaintext handshake.
- `kMaxVideoPayload` is deliberately 1348 bytes: 1400 MTU budget minus 12-byte packet header, 24-byte video header, and 16-byte AEAD tag.

## Logging (spdlog)

All three Windows binaries log through `core/include/remoteflash/log.h` (`remoteflash::log::info/warn/error/debug`, printf-style, trailing newline optional). Implementation notes that matter:

- Two sinks per process: a console sink with the bare `%v` pattern and a daily rotating file sink (`<app>_YYYY-MM-DD.log`, rolls at midnight) in `%APPDATA%/remoteflash/logs` (`$XDG_CONFIG_HOME/remoteflash/logs` or `~/.config` on Linux). Machine-readable status is a separate stdout-only channel: `log::event(name, value)` writes `@event <name> [value]`; the control center consumes those lines and never shows them in the UI log. `log::consoleOnly` is for secrets (the temporary password) and never reaches the file sink. Ordinary human log lines are no longer a parsed protocol, so the console pattern only has to keep event lines intact.
- Retention is 7 days: files older than that are pruned at startup, and an hourly background thread keeps pruning so long-running hosts do not accumulate logs forever.
- The settings page has a log section (path display, open-in-Explorer, clear button) backed by control/log_manager.h -> `remoteflash::log::clearAll()`. Windows cannot delete files held open by a running process, so clearAll drops the calling process's own file sink first (its own history always goes), and reports other processes' locked files as a residue count; those age out via the 7-day pruning anyway.
- GUI processes route qDebug/qWarning/qCritical (including Qt-internal warnings) into the same log via `shared/qt_log.h` `installQtLogHandler()`.
- Logging before init() still reaches the console with no file copy, so unit tests need no setup.
- Logs flush on every message: volume is low (stats once per second) and crash forensics need the tail.

## Conventions and gotchas

- Wire-protocol and crypto changes always land for every endpoint in the same commit: Windows host, Windows client, Android (mobile builds the same session/stream_net.cpp) and the relay servers. Session code is shared through session/ and core/ exactly so endpoints cannot drift; never patch one platform's copy of shared logic, and treat any per-platform divergence in handshake/pairing behavior as a release blocker.
- Source files use CRLF line endings.
- The media path uses native sockets on dedicated threads, never `QUdpSocket`.
- The unified GUI intentionally keeps capture/encoding/input injection in the separate `remoteflash_host.exe` child process. This isolates GUI crashes from the real-time media path, lets stdout be parsed for password/status/log lines, and preserves the future option of running the same backend as a service. Do not casually move the host pipeline into the Qt process.
- Do not use `SO_RCVTIMEO` for receive timeouts on Windows: a timed-out receive can swallow a datagram. `UdpSocket` waits with `WSAPoll`.
- Encoded P-frames must not be dropped individually. Drop before encoding, or drop everything and resync on a key frame (`Reassembler::reset`).
- The AMF encoder is pipelined: `FfmpegEncoder::submit` never waits, `poll` collects finished packets.
- NVENC picks up runtime `AVCodecContext` bitrate changes through its reconfigure API. FFmpeg's AMF wrapper does not, so AMF adaptation reopens only the encoder/converter (not DXGI) and forces IDR; reopening is throttled to avoid keyframe churn.
- An SRV spanning the decoder's whole NV12 texture array fails on AMD; the renderer creates one view per slice.
- The host paces fragments at 1.25x the current adaptive/encoder bitrate (whichever is currently higher); bursting whole frames into the socket at once overflows narrow links (Tailscale, Wi-Fi).
- Loss recovery: the client NACKs missing fragments (parallel across frames), the host retransmits from a 64-frame ring buffer with a 5 ms per-fragment cooldown. The reassembler gives up on a frame only after it has been the chain blocker for one RTT-adaptive timeout; fully-lost frames heal via keyframe.
- Do not NACK holes past the highest received fragment index immediately: paced serialization may simply not have sent them yet. Holes below the highest received index are provably lost; tail holes wait for a newer frame or a serialization grace period. NACKing future fragments caused a loopback retransmit storm.
- Input: QML posts events to StreamClient, the net thread sends each key/button event 3 times (moves once, coalesced); the host dedups by event id and injects with SendInput. Keys use scan codes. Mouse coordinates use the actual DXGI output rectangle of the captured monitor. QML maps coordinates through the letterboxed video rectangle, not the whole window.
- On client window deactivation the client releases every pressed key; otherwise key-up events swallowed by focus changes stick on the host.
- System-wide hotkeys registered by other applications, Alt+Tab, the Windows key, Ctrl+Alt+Del, UAC, and secure desktops cannot be captured/injected by this user-mode design. Ctrl+Alt+Del/UAC need the future SYSTEM service milestone.
- The video does not include the cursor because DXGI desktop duplication excludes it. Instead the host polls GetCursorInfo at about 30 Hz and sends encrypted CursorPos messages (normalized position, visibility, small shape vocabulary); the client hides the local cursor over the stream and draws the remote cursor as a QML overlay. Standard cursor shapes are recognized by rendering and comparing cursor pixels because GetCursorInfo cursor handles do not compare equal to LoadCursor handles. The host is explicitly Per-Monitor V2 DPI aware so cursor, DXGI, and SendInput coordinates share the same pixel space. Custom/unknown cursor shapes fall back to an arrow.

## Protocol v3 (2026, implemented)

The wire protocol is now v3 only - no v2 compatibility. `PROTOCOL-v3.md` is the normative spec and `PROTOCOL-v3-implementation.md` the code map.

- **SessionOpen / AllowUpdate / SessionConfig**: capability and authorization bits are negotiated per session. `caps` is fixed; `allow` moves by revision. Every permission-gated message carries `auth = senderAllowRev:u64, receiverAllowRev:u64`. Effective permission is the intersection of both caps and both allows, with bit 5 gated by bit 3. The host's single activation slot (`core/session_state.h`) accepts one candidate's SessionOpen; identical retries replay the stored reply; different content is a protocol error. Temporary-password rotation happens once, on the first accepted SessionOpen, not on the handshake.
- **InputOp**: one ordered reliable stream (`kind`: Key/CommitText/Edit/Button/Wheel/ReleaseAll/Paste) with seq starting at 1 per activation. `InputPipeline` buffers 64 ops / 256 KiB / 5 s; stale-auth ops consume their seq without executing. Realtime pointer movement is a separate latest-wins `PointerMove` control record carrying `afterOp`.
- **Clipboard**: `ClipUpdate` (mode text/clear, Lamport clock) and `ClipResult`; host writes result after the OS clipboard write. Host and client both suppress echo by content and track applied `(clock, origin)`; local copies invalidate versioned-paste targets. Clipboard authorization defaults off on the controlling client.
- **Files**: FileMeta/FileChunk include `auth`; every meta/chunk is answered with FileResult (part `0xffffffff` = meta). Revocation closes in-progress handles; empty files complete at meta acceptance.
- **Full-load probe**: after 2 s without a first frame on an activated UDP path, the client sends ProbeRequest; the host replies ProbeData (encrypted record exactly 1400 bytes) then ProbeSent. Three failed rounds (with small packets still flowing) trigger a TCP failover; any valid ProbeData cancels it.
- **TCP plane**: master and forwarder each listen on UDP and TCP (47810/47811); TCP records are u16 length-framed (1..1400) both for TFR3 control and session traffic. Hosts register on both transports; a TCP lookup only matches TCP-registered hosts/forwarders. The client races TCP after 2 s without a bidirectional UDP proof, or immediately when UDP is unavailable. `REMOTEFLASH_TCP_ONLY=1` is the test hook for the UDP-disabled acceptance case. The TCP session still requires authenticated Pong proof, then sends SessionOpen; a full-load failover sends Bye on the old path before opening on TCP.
- **Rendezvous**: `TFR3` magic only. `Register` carries the mandatory host ed25519 public key; successful `LookupReply` carries it to the client; host signatures over the 65-byte transcript are required in device-id mode.

## Current milestone state

- M1 link, M2 loss recovery, M3 input/encryption, and M4 adaptive bitrate/frame-rate control are implemented. LAN broadcast auto-discovery was implemented in M3 but later removed; clients now require an explicit unicast host address. The M6 local remote-cursor overlay (position, visibility, common shapes) is implemented.
- The unified Qt dashboard is implemented: remote-control and host-sharing tabs, persistent form settings, host process password/status/log display, in-process remote video view, CLI direct-connect compatibility, and portable post-build deployment of Qt plus a side-by-side `remoteflash_host.exe`.
- M4 details: the client sends encrypted Feedback every 500 ms (window packet loss, unrecoverable frames, RTT, smoothed capture-to-decode latency). The host AIMD controller starts conservatively, probes upward on clean windows, backs off on queueing delay, very high loss, or repeated unrecoverable frames, and steps fps down/up through 144/120/90/60/30-style levels. Isolated repaired loss does not by itself reduce bitrate.
- NVENC runtime bitrate adjustment is implemented from FFmpeg's documented reconfigure path but still needs real NVIDIA-machine validation. Tailscale/DERP validation is also still needed.

## Relay server (tf_relay)

`relay/` builds `tf_relay`, an untrusted UDP rendezvous/forwarding server that is written on libuv (event loop, timers, cross-platform sockets), portable across Windows and Linux. Design decisions confirmed with the user: direct-first with automatic relay fallback, hosts auto-register whenever a relay address is configured, and the relay must stay Linux-deployable.

- Control messages (`core/include/remoteflash/relay_protocol.h`) start with magic `TFR1` so the relay infrastructure can tell them apart from opaque remoteflash traffic. Hosts send `Register{id}` every 10 s **from the same socket that receives client traffic** — a separate socket would create a NAT mapping the master cannot use to push PairOffer. Clients send `LookupId`; on a hit the master mints a pairing token, tells both sides which forwarder to use, and the forwarder relays all non-control datagrams verbatim in both directions while hole punching is attempted.
- The relay is zero-knowledge: remoteflash traffic is end-to-end encrypted before it reaches the relay, so pairing is only a rendezvous hint. Registrations expire after 35 s without heartbeat, pairings after 90 s idle.
- The relay needs large UDP buffers (8 MB via uv_recv/send_buffer_size); default buffers dropped keyframe bursts even on loopback. Forwarding uses uv_udp_try_send: a congested kernel buffer drops the datagram instead of queueing it, which is correct because the remoteflash protocol already treats it as ordinary recoverable loss and relay-side queueing would only add latency.
- Client fallback (`stream_client.cpp`): after 4 s without successful authentication on the direct path, the client sends a Lookup to the relay; on `LookupReply Ok` it retargets traffic at the forwarder endpoint. If encryption is not up within 5 s after pairing (lost/deferred PairOffer), the client looks the id up again and adopts the fresh token/forwarder. No other protocol change — the host replies to whatever address packets arrive from.
- A PairOffer or PeerInfo arriving while the host has a live encrypted session must not disturb it. The host stashes the newest PairOffer for up to 30 s and applies it only once no live session remains; PeerInfo during a live session is ignored.
- CLI: `remoteflash_host --relay host[:port]`, `remoteflash_client --relay host[:port]` (default relay port 47810). GUI: relay address lives in the settings dialog (shared by both roles); the dashboard passes it to both the embedded host process and remote connections.
- Verified on loopback with the direct path deliberately broken (wrong port): fallback kicks in after ~4 s, pairs through the relay, and the encrypted stream runs clean (0 loss / 0 nacks / 0 rtx).
## Device ids and rendezvous

Every host owns a persistent 9-digit device id: generated once with cryptoRandomUniform, stored in `%APPDATA%\remoteflash\device.id`, overridable with `--id`. The id is the ONLY rendezvous handle at the master; passwords are pure end-to-end keying material and never used as lookup keys anywhere.

- Register carries `{id}` only. A live registration owned by a different endpoint answers `RegisterAck{IdCollision}`; after 5 consecutive collisions (~50 s, which safely covers the stale-entry window after our own reboot) the host generates and persists a fresh id. Stale entries (>10 s without heartbeat) are handed over silently, so ordinary restarts never change the id.
- Clients connect either by IP (direct only - there is no relay fallback without a device id) or by 9-digit device id. ID mode has no direct-first phase: the first lookup goes out immediately and retries every 2 s, so rendezvous is typically sub-second.
- The dashboard uses one unified input: 9 digits means device id, anything else is parsed as an IP/hostname. IP connectivity is preserved but no longer has dedicated UI. The share card shows the device id (grouped 3-3-3) and the current temporary password, both copyable.


## Reliable control layer + clipboard sync

- core/include/tf/reliable.h is a header-only reliable message layer inside the encrypted control channel: fragmentation (960-byte payloads, max 64 fragments = 61440 bytes per message), bitmap acks, retransmission at clamped RTT-scaled intervals, duplicate suppression with late-ack memory. The first byte of each message is a ReliableApp tag (protocol.h) so file transfer can share the layer later. Message ids are per-sender and monotonic across 
eset(); both endpoints reset Tx/Rx on the rising edge of session encryption so no stale retransmission or half-message leaks into a new session.
- Text clipboard syncs bidirectionally over this layer, capped at kClipboardMaxBytes (256 KB, protocol.h). Host side: a polling thread watches GetClipboardSequenceNumber (no message-only window needed) and owns all user32 clipboard interaction; UTF-8 on the wire. Client side: QClipboard::dataChanged in VideoItem. Echo suppression is content-based on both ends (compare against last applied/sent text) - no tokens, no loops. Everything is gated on the encrypted session; clipboard content never travels before the handshake completes.
- Verified on loopback: both directions end-to-end (host detects/sends, client receives/applies and vice versa), echo suppression, and retransmission unit tests covering loss/reorder/duplication in tests/core_tests.cpp. Note that same-machine testing is degenerate (one physical clipboard shared by both ends) - content-level directionality should be re-verified on two real machines.

## File transfer v1

- Drag files onto the session window to upload them to the host; they land in `Downloads\remoteflash` on the host (name sanitized to a bare filename, deduplicated with a numeric suffix). One file at a time, queued in drop order.
- Wire protocol on the reliable layer: each chunk is its own reliable message ([FileChunk tag, fileId, chunkIndex, 56 KB data]), so per-chunk loss recovery comes from the layer and chunks may complete out of order - the receiver writes by offset. FileMeta must be acked before chunks flow (reliable messages are unordered). Sender progress is exact and free: a chunk has arrived precisely when its reliable message is fully acked (ReliableTx::onAck returns completed ids, queue() returns the assigned id).
- The sender streams from disk chunk by chunk as the 6-message window frees (never loads whole files into memory); the network thread does the small reads/writes directly (~56 KB each, sub-millisecond).
- Incomplete files: if chunks stop arriving for 60 s the receiver closes the handle and keeps the partial file (no resume yet).
- Verified end-to-end on loopback: 2 MB random payload SHA-256-identical, empty-file edge case, video streaming unaffected during transfer. Test hook: REMOTEFLASH_TEST_SEND_FILE=path queues an upload at client startup. QML drag-drop wiring itself is thin but only visually verified.

## File transfer roadmap (deferred, in priority order)

1. host -> client download direction. The protocol is symmetric in
   principle, but the receiver logic currently lives only on the host and
   the sender only on the client; both sides need both roles, plus a UI
   concept for requesting a file from the remote machine.
2. Resume for interrupted transfers: keep partial files keyed by
   (name, size) plus their received-chunk bitmap, and let FileMeta carry
   a content hash or chunk bitmap so the sender skips chunks the receiver
   already has.
3. Remote file browser (large QML effort): directory listing/navigating
   over the reliable layer, replacing drag-only sending with a two-pane
   transfer UI.
4. Image/rich clipboard sync (beyond the current 56 KB text cap, which is
   tied to the reliable message cap of 60 KB - images need the chunked
   file machinery reused as a clipboard pipe).
5. Transfer cancellation and pause; per-transfer speed in the progress UI.
6. Multi-file parallelism (the wire format already carries fileId; the
   sender serializes strictly for simplicity).

## Build output layout

- Everything runnable lands in uild/win-release/bin: all six executables plus the trimmed runtime DLL set and Qt plugin layout - the directory is directly usable and shippable as-is (~69 MB). Debug symbols go to uild/win-release/symbols.
- windeployqt is trimmed to what the app actually uses: Material is the forced style so all other Controls styles (Fusion/Imagine/Universal/Windows/FluentWinUI3) are excluded, plus qmltooling debugger plugins, TLS backends (plain UDP throughout) and the DXC shader compiler (custom shaders are precompiled .qsb). The style QML module dirs need manual removal because windeployqt cannot know the C++-forced style.
- Incremental linking is off (/INCREMENTAL:NO); --no-compiler-runtime keeps the vcredist installer out - machines need the MSVC runtime installed (practically universal).


## Installer packaging and CI (2026)

- `packaging/windows/remoteflash.iss` is the Inno Setup 6 script: it packs the whole portable `build/win-release/bin` layout (minus tests, relay servers, junk logs) and bundles `vc_redist.x64.exe` when present, installing it silently - the loose-DLL runtime is excluded by windeployqt (`--no-compiler-runtime`). Output: `remoteflash-alpha-<shortsha>-setup.exe` in `packaging/windows/Output/`. Local build: `powershell -File packaging/windows/build_installer.ps1` (hash defaults to `git rev-parse --short HEAD`). The AppId GUID is fixed - never change it.
- `.github/workflows/build-windows.yml` builds on windows-latest (Qt 6.10.3 via install-qt-action, msvc-dev-cmd, vcpkg). The `vcpkg_installed` tree is cached keyed on `vcpkg.json` because compiling ffmpeg takes most of an hour; a cache hit makes dependency setup a no-op. Every push to main rebuilds the rolling `alpha` prerelease: the old release+tag is deleted and recreated with the hash-named installer plus its `.sha256`. Artifacts are also kept on the workflow run for 30 days.
- `.github/workflows/build-android.yml` builds the Flutter Android client on ubuntu-latest. It installs the Flutter-pinned Android SDK/NDK, compiles libsodium+libuv with the arm64-android vcpkg triplet into the cached `mobile/vcpkg_installed` tree, runs `flutter test` (`mobile/flutter_app/test`) before `flutter build apk --release --target-platform android-arm64`, and uploads the hash-named APK plus `.sha256` as a 30-day artifact. It is not attached to the rolling alpha release yet because release signing is still the debug-key TODO in `android/app/build.gradle.kts`.
- Alpha is the only channel for now - the project is pre-release. When stable releases start, add tag-triggered versioning and stop deleting the rolling release.

## Per-session connection settings (2026)

Client-pushed, host-adaptive session configuration:

- **Protocol**: SessionConfig reliable message (ReliableApp tag + bitrateCapMbps u32 + fpsCap u16 + flags u8, bit0=clipboard). Sent by the client right after encryption is established and re-pushed on every change.
- **Host**: `HostSharedState g_shared` (host/shared_state.h) carries the clientCapBitrateMbps / clientCapFps atomics. Caps act as a ceiling on the adaptive controller (screen/encoder capability stays the upper bound); clamped each adaptation tick. Clipboard permission is the v3 `Allow` bit 3/4/5, not part of SessionConfig.
- **Client**: session process reads/writes QSettings category sessioncfg, key per target (ip:<addr> or id:<deviceId>) with values bitrate/fps/clipboard. Same store shared with the control-center process (org/app both remoteflash).
- **UI**: settings panel in the session window (RemoteView.qml) - bitrate presets (high def 8M / ultra 14M etc.), fps 30/60/100/120/144, clipboard sync toggle.
- Verified: caps applied live (8M clamp observed while adaptation wanted 13.8M), registry-seeded per-target values pushed on connect, clipboard off blocks sync, on allows it. Same-machine clipboard tests are degenerate (shared physical clipboard, client monitor usually wins the race) - direction-level verification needs two real machines.


## Weak-network hardening (2026)

Three fixes, all verified with a delay/loss UDP proxy harness:

- **Key frame storm throttle**: a stalled client re-asks for key frames constantly; each key frame is tens of times larger than a delta frame, so answering every request floods the exact link whose congestion caused the stall (self-sustaining collapse). Host now applies a 400 ms production cooldown (consumeKeyRequest in host/main.cpp, referenced against lastEncoderReinitUs since a reinit already implies a key frame); client scales its request interval to max(250ms, 2*RTT) instead of a fixed 100ms.
- **Graceful disconnect (Bye message)**: client sends 3 copies on shutdown; host tears the session down immediately instead of after the 3s keepalive timeout, which also locked out a fast-reconnecting client. Host shutdown now sends 3 encrypted Bye copies too; an AEAD-valid host Bye makes the client drop the session keys, log `client: host closed the session`, and immediately restart the plaintext handshake with a fresh key pair.
- **Bye session-teardown bug (the "close does not stop" report)**: the redundant Bye copies 2/3 still decrypted after copy 1 had torn down the endpoint; the generic pre-switch path then re-armed state.encrypted, but the reset inside the Bye case no longer ran (endpoint already null). encrypted=true was orphaned permanently - the timeout requires an endpoint so it never fired - and every future plaintext hello was ignored: the host rejected new clients forever. Fix: Bye kills the session keys in the network thread (copies can no longer decrypt), reset no longer depends on endpoint state, plus defensive sweep for encrypted-without-endpoint.

Testing weak networks: REMOTEFLASH_DROP_PERCENT hooks client-side video drops, but loopback RTT is too low to reproduce congestion collapse - use a delaying UDP proxy (client --port <proxy>) with realistic RTT (150-200ms) and loss (15-25%). stdout on the host is unbuffered via setvbuf; use stderr for diagnostics anyway.

## Planned

- Relay servers (master/forwarder) could embed UvSocket too; they have their
  own loops today and work fine, so this is optional cleanup. DONE for the
  host and client endpoints - see the uv_socket section below.
- TCP fallback transport for networks that block or badly shape UDP. Now that
  both endpoints sit on libuv this is much easier than before: the transport
  abstraction point exists; what is missing is stream framing and adaptation
  of the loss/recovery logic (NACKs become unnecessary; keyframe requests and
  the reliable control layer stay).


## Networking: shared libuv transport (core/uv_socket)

Both endpoints run their networking on UvSocket (core/include/remoteflash/uv_socket.h):
a libuv loop on its own thread per socket. Receives are dispatched to a callback
on the loop thread; sends are thread-safe queue + async wakeup, fire-and-forget
(congestion drops rather than building queue delay, same philosophy as the relay
servers). Periodic work (hello/keyreq throttles, ping, feedback, reliable pump,
nacks, input flush, relay path state machine) runs in one repeating 2 ms
housekeeping timer - the logic is exactly what the manual poll loop did, just
moved, not restructured. The netLoop/networkThread functions still run on their
own threads but only set up the callbacks and park: their frames hold the session
state the callbacks close over, so the state machines (hole punching, relay
upgrade, encryption handshake, reassembly) are untouched single-threaded code.
Client DNS resolution runs at the top of netLoop (retrying every 2 s), not in
start(), so the UI/Android caller thread never blocks in getaddrinfo.


## Passwords: temporary + permanent

Terminology note: there is no separate "PIN" concept - everything is a
password. The temporary one is just the rotating password.

Two password kinds authenticate sessions (the password is a key-derivation
input, not a verifier - see the crypto section):

- **Temporary password** (6 lowercase alphanumeric chars, no 0/o/1/l/i lookalikes): owned by the host, persisted in
  %APPDATA%/remoteflash/password.dat (the file's third line is the expiration
  mode). Two modes: `after-use` (default) rotates after its first successful use, and `daily` allows reuse until the
  local date changes. The date change is also a backstop in after-use mode, and manual refresh always rotates. Rotations
  print `access password: xxxxxx` through consoleOnly plus `@event password`.
  The control-center setting is passed as
  `--temp-password-mode after-use|daily` at launch and can switch live over stdin. `--password` overrides
  the whole lifecycle (fixed value, no rotation - standalone/testing).
- **Permanent password** (4-32 chars, optional): owned by the control center
  (QSettings, DPAPI-protected through `shared/secret_store.h`), never rotates. The control
  center passes it to a running host as `permanent <password>` on stdin at startup and
  when edited; the `--permanent-password` CLI flag remains for standalone use.
  Direct and ID-mode connections
  authenticate with it fine.

  Rendezvous carries NO password at all: the only lookup key at the master
  is the 9-digit device id. Registration is Register{id}, lookups are
  LookupId, and there is no password-keyed fallback path - an earlier design
  registered the temporary password at the master for IP-mode rescue, which
  both exposed it to the infrastructure and only helped a marginal scenario.
  IP mode is direct-only now. Passwords therefore genuinely never leave the
  end-to-end channel: the master and forwarders see device ids, pairing
  tokens and ciphertext, nothing else.

Host control channel: the control center talks to its host child over stdin,
one command per line: `quit` (graceful shutdown; EOF on pipe stdin also means the
parent died and shuts the host down), `rotate` (fresh temporary password),
`permanent <password>` / `permanent` (set/clear permanent), and
`tempmode after-use` / `tempmode daily` (switch expiration policy). host/passwords.cpp
is the lifecycle owner.

Multi-password handshake: the password mixes into the X25519 key derivation, so
the host cannot know which password a client used before decrypting. At hello
time it derives session keys for every valid password (two at most); if the
first encrypted control packet fails with the primary keys it tries the
alternates and promotes whichever decrypts. Only the first packet of a
session ever takes the fallback path. In after-use mode, rotation-on-use fires
when the winning key material came from the temporary password.

The client neither knows nor cares which kind it was given - 4-32 chars are
accepted everywhere (was: exactly 6 digits).

## Mobile (Android)

- `mobile/flutter_app/`: Flutter control-end client. dart:ffi bindings (rf_ffi.cpp)
  wrap the same C++ core; decode is still MediaCodec zero-copy, outputting to a
  SurfaceTextureEntry texture registered with the Flutter engine (no GPU->CPU copy
  despite the framework). MainActivity owns the texture/surface bridging and supplies
  filesDir so native code can store known_hosts through rf_set_state_dir.
  (Replaced the earlier Kotlin/Compose client, which was removed.)
- Deps: libsodium/libuv prebuilt in `mobile/vcpkg_installed/arm64-android`
  (vcpkg arm64-android triplet), linked by direct archive path in CMakeLists
  (find_package breaks under NDK find-root rules; vcpkg toolchain conflicts
  with AGP's forced toolchain). Build with --target-platform android-arm64:
  abiFilters alone does not stop AGP from building armeabi-v7a.
- Build: gradle 9.3.1 dist cached in ~/.gradle/wrapper/dists (no wrapper in repo);
  JAVA_HOME must point to jdk 17 in ~/.gradle/jdks; local.properties carries sdk.dir.
- Emulator testing is fully automatable: adb install, am start, input tap/text
  (coordinates at 1080x2400: target field 535,941; password 535,1140; connect 535,1644
  after keyevent 4 dismisses keyboard), screencap+pull for visual state.
  `adb emu rotate` exercises landscape/wide layouts; wait several seconds before
  screencap because a capture during rotation can show a partial black frame.
- Host loopback from emulator is 10.0.2.2. Password rotation races: use
  --permanent-password on host when testing multiple clients.
- KNOWN ARTIFACT: emulator software codec renders green-shifted video (luma fine,
  chroma zeroed) in both HEVC and H264 - proven to be the emulator's arm64-translation
  codec defect, NOT the stream: desktop client shows correct colors on the same
  stream, and AMF writes correct BT.709 VUI (verified with ffprobe). Confirm on
  real hardware before treating any color issue as a product bug.
- PowerShell reads files as GBK by default: UTF-8 Kotlin/C++ sources display as
  mojibake in Get-Content but are fine on disk. Verify with python -X utf8 instead.
- Android native stderr is invisible in logcat: fprintf(stderr) instrumentation
  in shared session/core code produces NOTHING on Android. Use __android_log_print
  for Android-side visibility, or reproduce the scenario with the desktop client
  on loopback where stderr works.
- Desktop client CLI requires --host/--password flags (no positional args) and
  the password must pass the 4-32 char validation or the client prints usage and
  exits silently. A test that "shows no output" may simply be a client that never
  started - always verify the process actually connected before drawing conclusions
  from missing log lines. Several hours of "reliable channel broken" debugging
  traced back to exactly this measurement artifact; the channel was never broken.
- adb shell input text types through composition/commit batches, which exercises
  the keyboard diff sync in ways real IME typing does not. Transient composition
  states currently get synced as text (host sees intermediate characters). If real
  IME testing shows garbage, gate the sync on composition == null in SessionScreen.
- The host accepts plaintext hellos only in the tight kPlaintextHelloSize..+3
  length range (a security gate so encrypted traffic can never be mistaken for
  a handshake), with exact per-flag length enforced after parsing. ANY change
  to the hello wire format must update kPlaintextHelloSize handling in
  host_network.cpp or the handshake silently dies - this cost a full debugging
  round when codec caps added one byte.
- Codec negotiation: client advertises kCodecCap* bitmask in every hello
  (hardware decoders preferred, software advertised only when no hardware
  exists). Host prefers its configured codec when the client supports it,
  otherwise rebuilds the encode pipeline for the best mutual codec. VideoHeader
  carries the actual codec per frame, so clients adapt mid-stream. Android
  queries MediaCodecList in Kotlin; desktop advertises both unconditionally.

- Session state reaches the UI through `ClientStats::failReason` (SessionFail enum
  in session/stream_client.h, set by the net thread, cleared by valid traffic) plus
  rttUs >= 0 as "connected"; `rf_state` packs both. The Flutter HomeTab waits on
  `waitConnected` before opening the session page, so a wrong password / key change
  / timeout is an error message, not a black screen. Auth failure is a heuristic:
  KeyReply accepted but nothing decrypted for 4 s.
- IME text sync is ONE ordered reliable stream: Dart sends a TextInput string in
  which '\b' means backspace and '\n' / '\t' mean Enter / Tab; the host maps those
  to real VK keys in injectUnicodeText. Never send backspaces as scan-code keys
  next to text again - the Input channel and the reliable channel are unordered
  relative to each other.
- Decode loop (session_holder.h) drains MediaCodec output on pop timeouts too;
  draining only after a feed left the last frame of a static screen undisplayed.
  The decode thread owns its own ANativeWindow reference, swapped by generation
  counter, not pointer equality.
- rf_start / rf_stop / rf_destroy run through Isolate.run (they block);
  SessionController.stop() is re-entrancy safe via a tracked future.
- Backgrounding sends SessionConfig 1 Mbps / 5 fps, resume restores the preset and
  requests a key frame. The host ignores a 0 cap (keeps the previous one), so the
  "unlimited" preset is sent as 100 Mbps / 240 fps.
- Recent-connection passwords are stored AES-GCM encrypted with an AndroidKeyStore
  key (MainActivity encrypt/decrypt channel methods); legacy plaintext entries
  migrate on load. Release signing reads android/key.properties when present,
  otherwise falls back to debug signing.
- Still open on mobile: createSurfaceTexture -> createSurfaceProducer migration
  (needs real-device latency check), file transfer UI, host cursor shape, x86_64
  ABI, CI release keystore, applicationId still com.remoteflash.remoteflash_flutter.
## Windows visual verification: DPI-aware capture is mandatory

winshot.py captures a Qt window by title via PrintWindow. It MUST call
SetProcessDPIAware() before any other win32 call: on a scaled display
(e.g. 2560x1440 at 150%) a DPI-unaware process gets virtualized
coordinates - GetWindowRect reports roughly logical pixels and PrintWindow
captures only the left fraction of the real window. Symptom looks exactly
like a content-scaling or layout bug (sidebar too wide, right-side content
clipped) and cost hours once. Qt high-DPI rendering was never broken.

## Service mode: SYSTEM host in the console session (2026)

`remoteflash_service.exe` (`service/`) is a LocalSystem auto-start service. It
exists for what a per-user host cannot do: capture and input at the sign-in
screen, on the lock screen and on UAC prompts. It launches
`remoteflash_host.exe` into the active console session using a **duplicated
SYSTEM token** whose `TokenSessionId` is set to that session, with
`lpDesktop = winsta0\default`, stdin/stdout redirected to pipes and an
explicit handle-inheritance list. Do not switch this to the user's token: it
does not exist before logon, and a user-token process cannot open the secure
desktop's input desktop (DXGI duplication of the secure desktop requires
LocalSystem). `--console` runs the same broker without the SCM for development
and falls back to `CreateProcess` when elevated privileges are unavailable.

The host's stdin/stdout line protocol is deliberately unchanged: the service is
simply its parent, and brokers that channel to the control center over the
named pipe `\\.\pipe\remoteflash-service` (`PIPE_REJECT_REMOTE_CLIENTS`, ACL:
SYSTEM, Administrators and Interactive). The privileged part - the SYSTEM
capture host - stays behind the service, and launching it needs consent: the
service rejects a `start` from a non-elevated client with
`@event service error elevation-required`, and the control center responds by
launching itself with `--elevated-start` through UAC. That helper (no window,
no singleton) re-reads the persisted host config and permanent password,
re-sends the command as an elevated client and exits; the normal control
center keeps running unprivileged and just receives the events. Config
changes while the host is already running are accepted without re-consent.
Every connection is additionally checked against the *active console session*
(`GetNamedPipeClientProcessId` -> `ProcessIdToSessionId`): only the user
sitting at the console, who could already capture that screen by logging in,
may drive it; RDP/background/FUS sessions are disconnected, and clients are
re-checked when the console moves (fast user switching). A rejected session
reports why and does not fall back to a portable host, which would fight the
service for the port. The wire contract is
`shared/service_protocol.h`: `start port=... fps=... codec=...` (a full config
line), `stop`, `rotate`, `permanent <pw>`, `tempmode ...` down; host output
lines verbatim plus `@event service starting|running|waiting-session|stopped|
exited N|failed <reason>` up. On connect the service replays a 300-line log
ring (ordinary lines only) and the last `@event` value per name, so a control
center started later still sees the current password, device id and state.

State: `host --state-dir` moves device.id, identity.key, password.dat and logs
under `C:\ProgramData\remoteflash`, and `state_dir.h` hardens that directory to
a SYSTEM+Administrators DACL with inheritance removed (the identity key and
the temporary password must not be user-readable). `remoteflash_service.exe
--install` migrates the installing user's three files, copies nothing over an
existing destination, and stores the permanent password in `permanent.dat`
protected with machine-scope DPAPI. The control center still never puts the
permanent password on a command line: it goes over the pipe, then the service
writes it to the host's stdin.

Lifetime semantics: the host belongs to the control center connection, not to
the service. The last control center to disconnect (quit, crash, logoff)
stops the host, exactly like the portable job-object model - the service never
leaves a SYSTEM capture host running behind the user's back, and it never
auto-starts one at boot. The service persists the host config in
`service.ini` (not `wanted`), restarts the host with 1/2/4/8/16/30 s backoff
while a control center is connected, relaunches it when the console session id
changes, and re-asserts the configuration when a control center reconnects.
Consequence: lock screen and UAC prompts in a running session are covered, but
the sign-in screen *after logoff* is not (the control center is terminated at
logoff). A persistent background agent is a separate product decision, not a
side effect of the service. `HostProcess` detects the service with a
zero-timeout `WaitNamedPipe` and switches to `ServiceLink`; without the
service it keeps the old QProcess path.

Desktop following is a per-thread property: the capture thread calls
`followInputDesktopNow()` before every `DuplicateOutput` restart, and the
network (uv loop) thread calls the throttled `followInputDesktop()` before
input injection and cursor polling, because `SendInput`, `GetCursorInfo` and
`GetDC` are desktop-scoped. A portable per-user host simply fails to open the
secure desktop and keeps the old behaviour. `SetThreadDesktop` only works on a
thread that owns no windows or hooks, which is true for both those threads.

The file receiver runs as SYSTEM, so it impersonates the console user
(`WTSQueryUserToken` for the process's own session) to resolve Downloads and to
create the file; later chunk writes use the already-open handle. Without that,
files would land in the system profile, and a junction planted by the user
would be followed with SYSTEM rights.

Verification still needs a real machine: sign-in screen, lock screen, UAC, fast
user switching, and a client that connects before any logon. Ctrl+Alt+Del
injection (`SendSAS` from the service) and seamless reconnects across a
logon/logoff are not implemented yet; both are listed in TODO.md.
