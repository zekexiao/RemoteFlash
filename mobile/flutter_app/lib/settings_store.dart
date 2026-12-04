// Persistent app settings, backed by shared_preferences. Kept deliberately
// flat: the mobile client has a small fixed set of tunables, so a typed
// wrapper beats a generic key-value bag.
//
// Secrets (relay access key, account token) are never stored in plaintext;
// they persist as blobs encrypted through the platform keystore (see
// password_cipher.dart). When the cipher is unavailable the secret is dropped
// rather than written raw.
//
// Connection history and saved devices live in DeviceStore, which mirrors the
// desktop control center's DeviceModel.
import 'package:flutter/foundation.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'password_cipher.dart';

export 'password_cipher.dart';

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
    notifyListeners();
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
}
