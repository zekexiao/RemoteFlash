// dart:ffi bindings for the native remoteflash session plus the session
// controller the UI drives. Surface passing is the one operation that cannot
// cross ffi (a Surface jobject lives on the platform side), so texture
// wiring goes through the method channel implemented in MainActivity.kt.
import 'dart:async';
import 'dart:ffi' as ffi;
import 'package:ffi/ffi.dart' as pkgffi;
import 'package:ffi/ffi.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

final ffi.DynamicLibrary _lib = ffi.DynamicLibrary.open('libremoteflash_jni.so');

typedef _cCreate = ffi.Pointer<ffi.Void> Function();
typedef _dCreate = ffi.Pointer<ffi.Void> Function();
typedef _cDestroy = ffi.Void Function(ffi.Pointer<ffi.Void>);
typedef _dDestroy = void Function(ffi.Pointer<ffi.Void>);
typedef _cStateDir = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>);
typedef _dStateDir = void Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>);
typedef _cStart = ffi.Int32 Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>, ffi.Int32,
    ffi.Pointer<pkgffi.Utf8>, ffi.Pointer<pkgffi.Utf8>, ffi.Pointer<pkgffi.Utf8>, ffi.Int32, ffi.Int32);
typedef _dStart = int Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>, int,
    ffi.Pointer<pkgffi.Utf8>, ffi.Pointer<pkgffi.Utf8>, ffi.Pointer<pkgffi.Utf8>, int, int);
typedef _cStop = ffi.Void Function(ffi.Pointer<ffi.Void>);
typedef _dStop = void Function(ffi.Pointer<ffi.Void>);
typedef _cMove = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Double, ffi.Double);
typedef _dMove = void Function(ffi.Pointer<ffi.Void>, double, double);
typedef _cButton = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32, ffi.Int32, ffi.Double, ffi.Double);
typedef _dButton = void Function(ffi.Pointer<ffi.Void>, int, int, double, double);
typedef _cWheel = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32);
typedef _dWheel = void Function(ffi.Pointer<ffi.Void>, int);
typedef _cKey = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32, ffi.Int32);
typedef _dKey = void Function(ffi.Pointer<ffi.Void>, int, int);
typedef _cText = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>);
typedef _dText = void Function(ffi.Pointer<ffi.Void>, ffi.Pointer<pkgffi.Utf8>);
typedef _cCfg = ffi.Void Function(ffi.Pointer<ffi.Void>, ffi.Int32, ffi.Int32);
typedef _dCfg = void Function(ffi.Pointer<ffi.Void>, int, int);
typedef _cFetchClip = ffi.Pointer<pkgffi.Utf8> Function(ffi.Pointer<ffi.Void>);
typedef _dFetchClip = ffi.Pointer<pkgffi.Utf8> Function(ffi.Pointer<ffi.Void>);
typedef _cFreeStr = ffi.Void Function(ffi.Pointer<pkgffi.Utf8>);
typedef _dFreeStr = void Function(ffi.Pointer<pkgffi.Utf8>);
typedef _cStats = ffi.Int32 Function(ffi.Pointer<ffi.Void>, ffi.Pointer<ffi.Int64>);
typedef _dStats = int Function(ffi.Pointer<ffi.Void>, ffi.Pointer<ffi.Int64>);

final _create = _lib.lookupFunction<_cCreate, _dCreate>('rf_create');
final _destroy = _lib.lookupFunction<_cDestroy, _dDestroy>('rf_destroy');
final _setStateDir = _lib.lookupFunction<_cStateDir, _dStateDir>('rf_set_state_dir');
final _start = _lib.lookupFunction<_cStart, _dStart>('rf_start');
final _stop = _lib.lookupFunction<_cStop, _dStop>('rf_stop');
final _move = _lib.lookupFunction<_cMove, _dMove>('rf_mouse_move');
final _button = _lib.lookupFunction<_cButton, _dButton>('rf_mouse_button');
final _wheel = _lib.lookupFunction<_cWheel, _dWheel>('rf_wheel');
final _key = _lib.lookupFunction<_cKey, _dKey>('rf_key');
final _postText = _lib.lookupFunction<_cText, _dText>('rf_post_text');
final _setConfig = _lib.lookupFunction<_cCfg, _dCfg>('rf_set_config');
final _postClip = _lib.lookupFunction<_cText, _dText>('rf_post_clipboard');
final _fetchClip = _lib.lookupFunction<_cFetchClip, _dFetchClip>('rf_fetch_clipboard');
final _freeStr = _lib.lookupFunction<_cFreeStr, _dFreeStr>('rf_free_string');
final _fillStats = _lib.lookupFunction<_cStats, _dStats>('rf_fill_stats');

class SessionStats {
  int decodedFps = 0;
  int width = 0;
  int height = 0;
  double rttMs = 0;
  double decodeMs = 0;
  double mbps = 0;
  bool connected = false;
}

// One native session plus the polling/texture glue. Mirrors the Kotlin
// SessionController's surface.
class SessionController extends ChangeNotifier {
  static const _bridge = MethodChannel('remoteflash/bridge');

  ffi.Pointer<ffi.Void> _h = ffi.nullptr;
  Timer? _poll;
  int textureId = -1;
  final stats = SessionStats();

  bool get active => _h != ffi.nullptr;

  Future<bool> start(String host, int port, String password, String relay, String id, bool forceRelay) async {
    await stop();
    final h = _create();
    final hostP = host.toNativeUtf8();
    final passP = password.toNativeUtf8();
    final relayP = relay.toNativeUtf8();
    final idP = id.toNativeUtf8();
    int caps = 0;
    try {
      caps = await _bridge.invokeMethod<int>('queryCodecCaps') ?? 0;
    } catch (_) {}
    ffi.Pointer<pkgffi.Utf8>? stateDirP;
    try {
      final stateDir = await _bridge.invokeMethod<String>('filesDir');
      if (stateDir != null && stateDir.isNotEmpty) {
        stateDirP = stateDir.toNativeUtf8();
        _setStateDir(h, stateDirP);
      }
    } catch (_) {}
    final ok = _start(h, hostP, port, passP, relayP, idP, forceRelay ? 1 : 0, caps) != 0;
    if (stateDirP != null) pkgffi.malloc.free(stateDirP);
    pkgffi.malloc.free(hostP);
    pkgffi.malloc.free(passP);
    pkgffi.malloc.free(relayP);
    pkgffi.malloc.free(idP);
    if (!ok) {
      _destroy(h);
      return false;
    }
    _h = h;
    // Wire the decoder surface: the platform side creates the external
    // texture and hands its Surface to native; we render the texture id.
    try {
      textureId = await _bridge.invokeMethod<int>('createTexture', h.address) ?? -1;
    } catch (_) {
      textureId = -1;
    }
    final buf = pkgffi.calloc<ffi.Int64>(16);
    _poll = Timer.periodic(const Duration(seconds: 1), (_) {
      if (_fillStats(_h, buf) == 0) return;
      final v = List<int>.generate(16, (i) => buf[i]);
      final decoded = v[0];
      final bytes = v[2];
      final decodeTimeSum = v[6];
      stats.decodedFps = decoded;
      stats.width = v[4];
      stats.height = v[5];
      stats.rttMs = v[3] / 1000.0;
      stats.mbps = bytes * 8 / 1e6;
      stats.decodeMs = decoded > 0 ? decodeTimeSum / decoded / 1000.0 : 0;
      stats.connected = stats.rttMs > 0 || decoded > 0;
      notifyListeners();
    });
    return true;
  }

  Future<void> stop() async {
    _poll?.cancel();
    _poll = null;
    if (_h != ffi.nullptr) {
      try {
        await _bridge.invokeMethod('releaseTexture', _h.address);
      } catch (_) {}
      _stop(_h);
      _destroy(_h);
      _h = ffi.nullptr;
    }
    textureId = -1;
    stats.connected = false;
    notifyListeners();
  }

  void mouseMove(double x, double y) {
    if (active) _move(_h, x, y);
  }

  void mouseButton(int button, bool down, double x, double y) {
    if (active) _button(_h, button, down ? 1 : 0, x, y);
  }

  void wheel(int deltaY) {
    if (active) _wheel(_h, deltaY);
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
    if (active) _setConfig(_h, bitrateMbps, fps);
  }

  String? fetchClipboard() {
    if (!active) return null;
    final p = _fetchClip(_h);
    if (p == ffi.nullptr) return null;
    final s = p.toDartString();
    _freeStr(p);
    return s;
  }

  void postClipboard(String text) {
    if (!active) return;
    final p = text.toNativeUtf8();
    _postClip(_h, p);
    pkgffi.malloc.free(p);
  }
}
