// Password protection shared by the settings and device stores. The Android
// implementation delegates to the Keystore-backed AES-GCM bridge in
// MainActivity.kt; when the cipher is unavailable callers must drop the
// secret rather than ever writing it in the clear.
import 'package:flutter/services.dart';

abstract class PasswordCipher {
  Future<String?> encrypt(String plain);
  Future<String?> decrypt(String blob);
}

class KeystoreCipher implements PasswordCipher {
  static const _bridge = MethodChannel('remoteflash/bridge');

  @override
  Future<String?> encrypt(String plain) async {
    try {
      return await _bridge.invokeMethod<String>('encrypt', plain);
    } catch (_) {
      return null;
    }
  }

  @override
  Future<String?> decrypt(String blob) async {
    try {
      return await _bridge.invokeMethod<String>('decrypt', blob);
    } catch (_) {
      return null;
    }
  }
}
