// dart:ffi bindings for the native remoteflash session plus the session
// controller the UI drives. Surface passing is the one operation that cannot
// cross ffi (a Surface jobject lives on the platform side), so texture
// wiring goes through the method channel implemented in MainActivity.kt.
// ignore_for_file: camel_case_types
import 'dart:async';
import 'dart:ffi' as ffi;
import 'dart:io';
import 'dart:isolate';
import 'dart:math' as math;

import 'package:ffi/ffi.dart' as pkgffi;
import 'package:ffi/ffi.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

import 'account_client.dart';

final ffi.DynamicLibrary _lib = ffi.DynamicLibrary.open(
  'libremoteflash_jni.so',
);

typedef _cStateDir = ffi.Void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<pkgffi.Utf8>,
);
typedef _dStateDir = void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<pkgffi.Utf8>,
);
typedef _cStart = ffi.Int32 Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Int32,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<ffi.Void>,
  ffi.Int32,
  ffi.Int32,
  ffi.Int32,
);
typedef _dStart = int Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<pkgffi.Utf8>,
  int,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<pkgffi.Utf8>,
  ffi.Pointer<ffi.Void>,
  int,
  int,
  int,
);
typedef _cMove = ffi.Void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Double,
  ffi.Double,
);
typedef _dMove = void Function(ffi.Pointer<ffi.Void>, double, double);
typedef _cButton = ffi.Void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Int32,
  ffi.Int32,
  ffi.Double,
  ffi.Double,
);
typedef _dButton = void Function(
  ffi.Pointer<ffi.Void>,
  int,
  int,
  double,
  double,
);
typedef _cWheel = ffi.Void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Int32,
  ffi.Int32,
  ffi.Double,
  ffi.Double,
);
typedef _dWheel = void Function(
  ffi.Pointer<ffi.Void>,
  int,
  int,
  double,
  double,
);
typedef _cKey = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32, ffi.Int32);
typedef _dKey = void Function(ffi.Pointer<ffi.Void>, int, int);
typedef _cText = ffi.Void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<pkgffi.Utf8>,
);
typedef _dText = void Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>);
typedef _cCfg = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32, ffi.Int32);
typedef _dCfg = void Function(ffi.Pointer<ffi.Void>, int, int);
typedef _cFetchClip = ffi.Pointer<pkgffi.Utf8> Function(ffi.Pointer<ffi.Void>);
typedef _dFetchClip = ffi.Pointer<pkgffi.Utf8> Function(ffi.Pointer<ffi.Void>);
typedef _cFreeStr = ffi.Void Function(ffi.Pointer<pkgffi.Utf8>);
typedef _dFreeStr = void Function(ffi.Pointer<pkgffi.Utf8>);
typedef _cStats = ffi.Int32 Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<ffi.Int64>,
);
typedef _dStats = int Function(ffi.Pointer<ffi.Void>, ffi.Pointer<ffi.Int64>);
typedef _cState = ffi.Int32 Function(ffi.Pointer<ffi.Void>);
typedef _dState = int Function(ffi.Pointer<ffi.Void>);
typedef _cKeyReq = ffi.Void Function(ffi.Pointer<ffi.Void>);
typedef _dKeyReq = void Function(ffi.Pointer<ffi.Void>);
typedef _cSetTicket = ffi.Void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<ffi.Void>,
  ffi.Int32,
);
typedef _dSetTicket = void Function(
  ffi.Pointer<ffi.Void>,
  ffi.Pointer<ffi.Void>,
  int,
);
typedef _cPrompt = ffi.Pointer<pkgffi.Utf8> Function(ffi.Pointer<ffi.Void>);
typedef _dPrompt = ffi.Pointer<pkgffi.Utf8> Function(ffi.Pointer<ffi.Void>);
typedef _cRespondKey = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32);
typedef _dRespondKey = void Function(ffi.Pointer<ffi.Void>, int);

final _setStateDir = _lib.lookupFunction<_cStateDir, _dStateDir>(
  'rf_set_state_dir',
);
final _start = _lib.lookupFunction<_cStart, _dStart>('rf_start');
final _move = _lib.lookupFunction<_cMove, _dMove>('rf_mouse_move');
final _button = _lib.lookupFunction<_cButton, _dButton>('rf_mouse_button');
final _wheel = _lib.lookupFunction<_cWheel, _dWheel>('rf_wheel');
final _key = _lib.lookupFunction<_cKey, _dKey>('rf_key');
final _postText = _lib.lookupFunction<_cText, _dText>('rf_post_text');
final _setConfig = _lib.lookupFunction<_cCfg, _dCfg>('rf_set_config');
final _postClip = _lib
    .lookupFunction<
      ffi.Int32 Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>),
      int Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>)
    >('rf_post_clipboard');
final _fetchClip = _lib.lookupFunction<_cFetchClip, _dFetchClip>(
  'rf_fetch_clipboard',
);
final _freeStr = _lib.lookupFunction<_cFreeStr, _dFreeStr>('rf_free_string');
final _fillStats = _lib.lookupFunction<_cStats, _dStats>('rf_fill_stats');
final _state = _lib.lookupFunction<_cState, _dState>('rf_state');
final _requestKeyFrame = _lib.lookupFunction<_cKeyReq, _dKeyReq>(
  'rf_request_key_frame',
);
final _networkChanged = _lib.lookupFunction<_cKeyReq, _dKeyReq>(
  'rf_network_changed',
);
final _setAccountTicket = _lib.lookupFunction<_cSetTicket, _dSetTicket>(
  'rf_set_account_ticket',
);
final _hostKeyPrompt = _lib.lookupFunction<_cPrompt, _dPrompt>(
  'rf_host_key_prompt',
);
final _respondHostKey = _lib.lookupFunction<_cRespondKey, _dRespondKey>(
  'rf_respond_host_key',
);

// rf_start blocks on getaddrinfo, so it must not run on the UI isolate.
// This is top-level on purpose: the isolate closure may capture only
// sendable primitives, never `this`.
Future<bool> _startOffThread(
  int addr,
  String host,
  int port,
  String password,
  String relay,
  String relayKey,
  String id,
  Uint8List? accountTicket,
  bool forceRelay,
  int caps,
  String? stateDir,
) {
  return Isolate.run(() {
    final h = ffi.Pointer<ffi.Void>.fromAddress(addr);
    final hostP = host.toNativeUtf8();
    final passP = password.toNativeUtf8();
    final relayP = relay.toNativeUtf8();
    final relayKeyP = relayKey.toNativeUtf8();
    final idP = id.toNativeUtf8();
    ffi.Pointer<ffi.Uint8>? ticketP;
    if (accountTicket != null && accountTicket.isNotEmpty) {
      ticketP = pkgffi.malloc.allocate<ffi.Uint8>(accountTicket.length);
      ticketP.asTypedList(accountTicket.length).setAll(0, accountTicket);
    }
    ffi.Pointer<pkgffi.Utf8>? stateDirP;
    if (stateDir != null) {
      stateDirP = stateDir.toNativeUtf8();
      _setStateDir(h, stateDirP);
    }
    final ok =
        _start(
          h,
          hostP,
          port,
          passP,
          relayP,
          relayKeyP,
          idP,
          ticketP?.cast<ffi.Void>() ?? ffi.nullptr,
          accountTicket?.length ?? 0,
          forceRelay ? 1 : 0,
          caps,
        ) !=
        0;
    if (stateDirP != null) pkgffi.malloc.free(stateDirP);
    if (ticketP != null) pkgffi.malloc.free(ticketP);
    pkgffi.malloc.free(hostP);
    pkgffi.malloc.free(passP);
    pkgffi.malloc.free(relayP);
    pkgffi.malloc.free(relayKeyP);
    pkgffi.malloc.free(idP);
    return ok;
  });
}

/// User-facing message for a SessionFail reason.
String sessionFailMessage(int reason) {
  switch (reason) {
    case 1:
      return '主机身份密钥已变更，已拒绝连接；主机若已重装，请在设置中清除已信任主机指纹后重试';
    case 2:
      return '协议版本不匹配，请同时升级两端';
    case 3:
      return '主机签名校验失败';
    case 4:
      return '无法打开网络套接字';
    case 5:
      return '密码错误或主机拒绝了连接';
    case 6:
      return '已拒绝主机指纹，未建立连接';
    default:
      return '连接超时：主机无响应';
  }
}

/// Deletes the pinned host identity file written by the native session. A host
/// reinstall changes its key, and the changed-key error blocks every reconnect
/// until the stale pin is removed.
Future<bool> clearKnownHosts() async {
  try {
    final dir = await SessionController._bridge.invokeMethod<String>(
      'filesDir',
    );
    if (dir == null || dir.isEmpty) return false;
    final file = File('$dir/known_hosts');
    if (!await file.exists()) return true;
    await file.delete();
    return true;
  } on PlatformException {
    return false;
  } on FileSystemException {
    return false;
  }
}

class SessionStats {
  int decodedFps = 0;
  int width = 0;
  int height = 0;
  double rttMs = 0;
  double decodeMs = 0;
  double mbps = 0;
  bool connected = false;
  int failReason = 0;
  // -1 unknown, 0 relay UDP, 1 direct UDP (punched), 2 TCP; score 0..1000.
  int pathKind = -1;
  int qualityScore = 0;
  int lossPermille = 0;
  double jitterMs = 0;
}

// One native session plus the polling/texture glue the Flutter UI drives.
class SessionController extends ChangeNotifier {
  static const _bridge = MethodChannel('remoteflash/bridge');

  SessionController() {
    // Android delivers default-network changes here; the session re-probes
    // its relay/direct/TCP paths and switches to the best survivor.
    _bridge.setMethodCallHandler((call) async {
      if (call.method == 'networkChanged' && _h != ffi.nullptr) {
        _networkChanged(_h);
      }
      return null;
    });
  }

  ffi.Pointer<ffi.Void> _h = ffi.nullptr;
  Timer? _poll;
  Timer? _ticketTimer;
  ffi.Pointer<ffi.Int64>? _statsBuf;
  Future<void>? _stopping;
  int _generation = 0;
  int textureId = -1;
  final stats = SessionStats();
  String? _lastClip;
  int _qualityBitrate = 0;
  int _qualityFps = 0;

  /// True when the account server definitively refused a ticket refresh
  /// (disabled account, deleted device, signed-out session). The UI uses it to
  /// explain why the session ended.
  bool accountRevoked = false;
  VoidCallback? onAccountRevoked;
  // Every successfully refreshed ticket is reported so the UI can cache it for
  // a cold start while the account server is unreachable.
  void Function(String deviceId, Uint8List ticket, int ttlSecs)? onTicket;
  // Non-empty while this session's ticket came from the account server. The
  // UI uses it to end the session on logout or an account switch.
  bool accountSession = false;
  String _accountTokenUsed = '';
  String get accountTokenUsed => _accountTokenUsed;

  bool get active => _h != ffi.nullptr;

  Future<bool> start(
    String host,
    int port,
    String password,
    String relay,
    String relayKey,
    Uint8List? accountTicket,
    String id,
    bool forceRelay, {
    String accountServer = '',
    String accountToken = '',
    int accountTicketTtlSecs = 0,
  }) async {
    accountRevoked = false;
    accountSession = false;
    _accountTokenUsed = '';
    final stopped = stop();
    final generation = _generation;
    await stopped;
    if (generation != _generation) return false;
    int? address;
    try {
      final caps = await _bridge.invokeMethod<int>('queryCodecCaps') ?? 0;
      final dir = await _bridge.invokeMethod<String>('filesDir');
      if (generation != _generation) return false;
      address = await _bridge.invokeMethod<int>('createSession');
      if (address == null || address == 0) return false;
      final idTexture = await _bridge.invokeMethod<int>(
        'createTexture',
        address,
      );
      if (idTexture == null || idTexture < 0 || generation != _generation) {
        return false;
      }
      if (!await _startOffThread(
        address,
        host,
        port,
        password,
        relay,
        relayKey,
        id,
        accountTicket,
        forceRelay,
        caps,
        dir,
      )) {
        return false;
      }
      if (generation != _generation) return false;
      _h = ffi.Pointer<ffi.Void>.fromAddress(address);
      textureId = idTexture;
      address = null;
      _startTicketRefresh(
        accountServer,
        accountToken,
        id,
        accountTicketTtlSecs,
      );
    } on PlatformException {
      return false;
    } finally {
      if (address != null) await _closePlatformSession(address);
    }
    _statsBuf = pkgffi.calloc<ffi.Int64>(22);
    _poll = Timer.periodic(const Duration(seconds: 1), (_) {
      final buf = _statsBuf;
      if (buf == null || _fillStats(_h, buf) == 0) return;
      final v = List<int>.generate(22, (i) => buf[i]);
      final decoded = v[0];
      final bytes = v[2];
      final decodeTimeSum = v[6];
      stats.decodedFps = decoded;
      stats.width = v[4];
      stats.height = v[5];
      stats.rttMs = v[3] / 1000.0;
      stats.mbps = bytes * 8 / 1e6;
      stats.decodeMs = decoded > 0 ? decodeTimeSum / decoded / 1000.0 : 0;
      stats.connected = v[16] == 1;
      stats.failReason = v[17];
      stats.pathKind = v[18];
      stats.qualityScore = v[19];
      stats.lossPermille = v[20];
      stats.jitterMs = v[21] / 1000.0;
      notifyListeners();
    });
    return true;
  }

  /// Reads the first-contact prompt as (target, fingerprint), or null. The
  /// native side returns a malloc'ed "target\nfingerprint" string.
  (String, String)? _readHostKeyPrompt() {
    if (_h == ffi.nullptr) return null;
    final p = _hostKeyPrompt(_h);
    if (p == ffi.nullptr) return null;
    try {
      final text = p.toDartString();
      final nl = text.indexOf('\n');
      if (nl < 0) return null;
      return (text.substring(0, nl), text.substring(nl + 1));
    } finally {
      _freeStr(p);
    }
  }

  /// True once the encrypted session is up; false on any reported failure
  /// (retrying a wrong password only feeds the host's auth limiter), an
  /// inactive session, or timeout. A direct first contact pauses here until
  /// [hostKeyPrompt] accepts or refuses the fingerprint; the timeout restarts
  /// after the answer.
  Future<bool> waitConnected(
    Duration timeout, {
    Future<bool> Function(String target, String fingerprint)? hostKeyPrompt,
  }) async {
    var deadline = DateTime.now().add(timeout);
    String? handledPrompt;
    for (;;) {
      if (!active) return false;
      final pending = _readHostKeyPrompt();
      if (pending != null) {
        final id = '${pending.$1}\n${pending.$2}';
        if (id != handledPrompt) {
          handledPrompt = id;
          final accept =
              await (hostKeyPrompt?.call(pending.$1, pending.$2) ??
                  Future.value(false));
          _respondHostKey(_h, accept ? 1 : 0);
          deadline = DateTime.now().add(timeout);
        }
        await Future.delayed(const Duration(milliseconds: 100));
        continue;
      }
      handledPrompt = null;
      final state = _state(_h);
      final reason = (state >> 8) & 0xff;
      stats.failReason = reason;
      if ((state & 1) != 0) return true;
      if (reason != 0) return false;
      if (DateTime.now().isAfter(deadline)) return false;
      await Future.delayed(const Duration(milliseconds: 100));
    }
  }

  Future<void> _closePlatformSession(int address) async {
    try {
      await _bridge.invokeMethod<void>('closeSession', address);
    } on MissingPluginException {
      // The Activity owns teardown when the engine has already detached.
    }
  }

  Future<void> stop() {
    ++_generation;
    if (_stopping != null) return _stopping!;
    final h = _h;
    _h = ffi.nullptr;
    _poll?.cancel();
    _poll = null;
    _ticketTimer?.cancel();
    _ticketTimer = null;
    final buf = _statsBuf;
    _statsBuf = null;
    if (buf != null) pkgffi.calloc.free(buf);
    void resetState() {
      textureId = -1;
      stats.connected = false;
      stats.failReason = 0;
      stats.decodedFps = 0;
      _lastClip = null;
    }

    if (h == ffi.nullptr) {
      resetState();
      notifyListeners();
      return Future.value();
    }
    final fut = () async {
      try {
        await _closePlatformSession(h.address);
      } finally {
        resetState();
        _stopping = null;
        notifyListeners();
      }
    }();
    _stopping = fut;
    return fut;
  }

  void _startTicketRefresh(
    String server,
    String token,
    String deviceId,
    int ttlSecs,
  ) {
    _ticketTimer?.cancel();
    _ticketTimer = null;
    if (server.isEmpty || token.isEmpty || deviceId.isEmpty) return;
    accountSession = true;
    _accountTokenUsed = token;
    _scheduleTicketRefresh(server, token, deviceId, ttlSecs);
  }

  void _scheduleTicketRefresh(
    String server,
    String token,
    String deviceId,
    int ttlSecs,
  ) {
    // Refresh at a third of the lifetime, at most every five minutes and no
    // more often than every 15 seconds. A missing expires_at falls back to the
    // server's default one-hour ticket.
    final ttl = ttlSecs > 0 ? ttlSecs : 3600;
    final delay = math.min(300, math.max(15, ttl ~/ 3));
    _ticketTimer = Timer(Duration(seconds: delay), () async {
      if (!active) return;
      try {
        final ticket = await AccountApi.ticket(server, token, deviceId);
        if (!active) return;
        _applyAccountTicket(ticket.bytes);
        final ttl = ticket.ttlSecs > 0 ? ticket.ttlSecs : 3600;
        onTicket?.call(deviceId, ticket.bytes, ttl);
        _scheduleTicketRefresh(server, token, deviceId, ttl);
      } on AccountException catch (e) {
        if (!active) return;
        if (e.status == 401 || e.status == 403 || e.status == 404) {
          // Definitively refused: disabled account, deleted device or an
          // invalidated login. End the established session instead of letting
          // it keep running.
          accountRevoked = true;
          _ticketTimer = null;
          final callback = onAccountRevoked;
          await stop();
          callback?.call();
        } else {
          // Network error or server hiccup: keep the session and retry soon.
          _scheduleTicketRefresh(server, token, deviceId, 180);
        }
      }
    });
  }

  void _applyAccountTicket(Uint8List ticket) {
    final p = pkgffi.malloc.allocate<ffi.Uint8>(ticket.length);
    try {
      p.asTypedList(ticket.length).setAll(0, ticket);
      _setAccountTicket(_h, p.cast<ffi.Void>(), ticket.length);
    } finally {
      pkgffi.malloc.free(p);
    }
  }

  double _lastX = 0.5;
  double _lastY = 0.5;

  void mouseMove(double x, double y) {
    _lastX = x;
    _lastY = y;
    if (active) _move(_h, x, y);
  }

  void mouseButton(int button, bool down, double x, double y) {
    _lastX = x;
    _lastY = y;
    if (active) _button(_h, button, down ? 1 : 0, x, y);
  }

  void wheel(int deltaY) {
    if (active) _wheel(_h, 0, deltaY, _lastX, _lastY);
  }

  void key(int scan, bool down) {
    if (active) _key(_h, scan, down ? 1 : 0);
  }

  void postText(String text) {
    if (!active || text.isEmpty) return;
    final p = text.toNativeUtf8();
    _postText(_h, p);
    pkgffi.malloc.free(p);
  }

  void setQuality(int bitrateMbps, int fps) {
    _qualityBitrate = bitrateMbps;
    _qualityFps = fps;
    // The host treats 0 as "leave unchanged", so the unlimited presets are
    // sent as ceilings high enough to never bite.
    if (active) {
      _setConfig(
        _h,
        bitrateMbps == 0 ? 100 : bitrateMbps,
        fps == 0 ? 240 : fps,
      );
    }
  }

  /// Backgrounding drops the session to a trickle; foregrounding restores
  /// the remembered quality and asks for a key frame so the picture
  /// recovers immediately.
  void setBackground(bool bg) {
    if (!active) return;
    if (bg) {
      _setConfig(_h, 1, 5);
    } else {
      _setConfig(
        _h,
        _qualityBitrate == 0 ? 100 : _qualityBitrate,
        _qualityFps == 0 ? 240 : _qualityFps,
      );
      _requestKeyFrame(_h);
    }
  }

  bool get _clipboardConnected => active && (_state(_h) & 1) != 0;

  Future<String> copyRemoteClipboard() async {
    if (!_clipboardConnected) return '会话未连接';
    final p = _fetchClip(_h);
    if (p != ffi.nullptr) {
      try {
        _lastClip = p.toDartString();
      } finally {
        _freeStr(p);
      }
    }
    final text = _lastClip;
    if (text == null || text.isEmpty) return '尚未收到文本，请先在远端复制文本';
    try {
      await Clipboard.setData(ClipboardData(text: text));
      return '已复制到手机剪贴板';
    } on PlatformException {
      return '无法写入手机剪贴板';
    }
  }

  Future<String> sendPhoneClipboard() async {
    if (!_clipboardConnected) return '会话未连接';
    final session = _poll;
    final ClipboardData? data;
    try {
      data = await Clipboard.getData(Clipboard.kTextPlain);
    } on PlatformException {
      return '无法读取手机剪贴板';
    }
    if (session != _poll || !_clipboardConnected) return '会话已变更，已取消发送';
    final text = data?.text;
    if (text == null || text.isEmpty) return '手机剪贴板中没有文本';
    if (text.contains('\u0000')) return '无法发送含空字符的文本';
    final p = text.toNativeUtf8();
    try {
      return switch (_postClip(_h, p)) {
        1 => '文本已加入发送队列',
        -1 => '文本超过剪贴板传输上限（56 KiB）',
        _ => '会话未连接',
      };
    } finally {
      pkgffi.malloc.free(p);
    }
  }
}
