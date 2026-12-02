// Persistent app settings and recent-connection history, backed by
// shared_preferences. Kept deliberately flat: the mobile client has a small
// fixed set of tunables, so a typed wrapper beats a generic key-value bag.
//
// Passwords are never stored in plaintext: recents carry a 'pw' blob
// encrypted through the platform keystore (see MainActivity.kt). When the
// cipher is unavailable the password is dropped rather than written raw.
import 'dart:convert';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:shared_preferences/shared_preferences.dart';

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

class RecentConnection {
  final String target; // device id or host address, as typed
  final String password;
  final int lastAtMs;

  const RecentConnection({required this.target, required this.password, required this.lastAtMs});
}

class SettingsStore extends ChangeNotifier {
  static const _kRelay = 'relay_server';
  static const _kRelayKey = 'relay_key';
  static const _kForceRelay = 'force_relay';
  static const _kAccountServer = 'account_server';
  static const _kAccountEmail = 'account_email';
  static const _kAccountToken = 'account_token';
  static const _kAccountPlan = 'account_plan';
  static const _kPort = 'host_port';
  static const _kDefaultQuality = 'default_quality'; // 0=省流 1=均衡 2=原画
  static const _kRecents = 'recent_connections';
  static const _maxRecents = 8;

  final PasswordCipher cipher;

  SettingsStore({PasswordCipher? cipher}) : cipher = cipher ?? KeystoreCipher();

  String relayServer = '';
  String relayKey = '';
  bool forceRelay = false;
  String accountServer = '';
  String accountEmail = '';
  String accountToken = '';
  String accountPlan = '';
  int hostPort = 47800;
  int defaultQuality = 1;
  List<RecentConnection> recents = [];

  Future<Map<String, dynamic>> _encodeRecent(RecentConnection e) async {
    final j = <String, dynamic>{'target': e.target, 'lastAt': e.lastAtMs};
    if (e.password.isNotEmpty) {
      final blob = await cipher.encrypt(e.password);
      if (blob != null) j['pw'] = blob;
    }
    return j;
  }

  Future<void> load() async {
    final p = await SharedPreferences.getInstance();
    relayServer = p.getString(_kRelay) ?? '';
    final relayKeyBlob = p.getString(_kRelayKey);
    if (relayKeyBlob != null && relayKeyBlob.isNotEmpty) {
      relayKey = await cipher.decrypt(relayKeyBlob) ?? '';
    }
    accountServer = p.getString(_kAccountServer) ?? '';
    accountEmail = p.getString(_kAccountEmail) ?? '';
    accountPlan = p.getString(_kAccountPlan) ?? '';
    final accountTokenBlob = p.getString(_kAccountToken);
    if (accountTokenBlob != null && accountTokenBlob.isNotEmpty) {
      accountToken = await cipher.decrypt(accountTokenBlob) ?? '';
    }
    forceRelay = p.getBool(_kForceRelay) ?? false;
    hostPort = p.getInt(_kPort) ?? 47800;
    defaultQuality = p.getInt(_kDefaultQuality) ?? 1;
    var legacySeen = false;
    final raw = p.getString(_kRecents);
    if (raw != null && raw.isNotEmpty) {
      try {
        final loaded = <RecentConnection>[];
        for (final e in jsonDecode(raw) as List) {
          final j = e as Map<String, dynamic>;
          var password = '';
          final blob = j['pw'] as String?;
          if (blob != null) {
            password = await cipher.decrypt(blob) ?? '';
          } else if (j['password'] is String) {
            // Legacy plaintext entry: use it once, then the save below
            // rewrites it encrypted (or drops it when encryption is out).
            password = j['password'] as String;
            legacySeen = true;
          }
          loaded.add(RecentConnection(
            target: j['target'] as String? ?? '',
            password: password,
            lastAtMs: j['lastAt'] as int? ?? 0,
          ));
        }
        recents = loaded;
      } catch (_) {
        recents = [];
      }
    }
    notifyListeners();
    if (legacySeen) await _save();
  }

  Future<void> _save() async {
    final p = await SharedPreferences.getInstance();
    await p.setString(_kRelay, relayServer);
    if (relayKey.isNotEmpty) {
      final blob = await cipher.encrypt(relayKey);
      if (blob != null) await p.setString(_kRelayKey, blob);
    } else {
      await p.remove(_kRelayKey);
    }
    await p.setBool(_kForceRelay, forceRelay);
    await p.setString(_kAccountServer, accountServer);
    await p.setString(_kAccountEmail, accountEmail);
    await p.setString(_kAccountPlan, accountPlan);
    if (accountToken.isNotEmpty) {
      final blob = await cipher.encrypt(accountToken);
      if (blob != null) await p.setString(_kAccountToken, blob);
    } else {
      await p.remove(_kAccountToken);
    }
    await p.setInt(_kPort, hostPort);
    await p.setInt(_kDefaultQuality, defaultQuality);
    final encoded = <Map<String, dynamic>>[];
    for (final e in recents) {
      encoded.add(await _encodeRecent(e));
    }
    await p.setString(_kRecents, jsonEncode(encoded));
  }

  Future<void> setRelayServer(String v) async {
    relayServer = v.trim();
    await _save();
    notifyListeners();
  }

  Future<void> setRelayKey(String v) async {
    relayKey = v.trim();
    await _save();
    notifyListeners();
  }

  Future<void> setAccountServer(String v) async {
    accountServer = v.trim();
    await _save();
    notifyListeners();
  }

  Future<void> setAccountEmail(String v) async {
    accountEmail = v.trim();
    await _save();
    notifyListeners();
  }

  Future<void> setAccountLogin(String server, String email, String token, String plan) async {
    accountServer = server.trim();
    accountEmail = email.trim();
    accountToken = token;
    accountPlan = plan;
    await _save();
    notifyListeners();
  }

  Future<void> clearAccount() async {
    accountToken = '';
    accountPlan = '';
    await _save();
    notifyListeners();
  }

  Future<void> setForceRelay(bool v) async {
    forceRelay = v;
    await _save();
    notifyListeners();
  }

  Future<void> setHostPort(int v) async {
    hostPort = v;
    await _save();
    notifyListeners();
  }

  Future<void> setDefaultQuality(int v) async {
    defaultQuality = v;
    await _save();
    notifyListeners();
  }

  /// Records a successful (or attempted) connection. Dedupes by target,
  /// keeping the newest password and bumping it to the front.
  Future<void> recordConnection(String target, String password) async {
    final t = target.trim();
    if (t.isEmpty) return;
    recents.removeWhere((e) => e.target == t);
    recents.insert(0, RecentConnection(target: t, password: password, lastAtMs: DateTime.now().millisecondsSinceEpoch));
    if (recents.length > _maxRecents) recents = recents.sublist(0, _maxRecents);
    await _save();
    notifyListeners();
  }

  Future<void> removeRecent(String target) async {
    recents.removeWhere((e) => e.target == target);
    await _save();
    notifyListeners();
  }
}
