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
import 'dart:convert';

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
  static const _kAccountEnabled = 'account_enabled';
  static const _kPort = 'host_port';
  static const _kDefaultQuality = 'default_quality'; // 0=省流 1=均衡 2=原画
  static const _kTicket = 'account_ticket';
  static const _kTicketDevice = 'account_ticket_device';
  static const _kTicketExpiry = 'account_ticket_expiry';

  final PasswordCipher cipher;

  SettingsStore({PasswordCipher? cipher}) : cipher = cipher ?? KeystoreCipher();

  String relayServer = '';
  String relayKey = '';
  bool forceRelay = false;
  String accountServer = '';
  String accountEmail = '';
  String accountToken = '';
  String accountPlan = '';
  // Optional account feature switch. Off by default; installations that were
  // already signed in before the switch existed migrate to on in load().
  bool accountEnabled = false;
  int hostPort = 47800;
  int defaultQuality = 1;

  // Last signed session ticket, kept encrypted so a cold start can still
  // connect by device id while the account server is unreachable. The master
  // re-checks revocation on every lookup, so a cached ticket never outlives
  // an account or device revocation.
  Uint8List? _ticketBytes;
  String _ticketDevice = '';
  int _ticketExpiresAt = 0;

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
    // Settings written before the account switch existed have no flag. A
    // configured server or saved token means the user already opted in.
    accountEnabled =
        p.getBool(_kAccountEnabled) ??
        (accountServer.isNotEmpty || accountToken.isNotEmpty);
    final ticketBlob = p.getString(_kTicket);
    if (ticketBlob != null && ticketBlob.isNotEmpty) {
      final encoded = await cipher.decrypt(ticketBlob);
      if (encoded != null && encoded.isNotEmpty) {
        try {
          _ticketBytes = base64Decode(encoded);
        } on FormatException {
          _ticketBytes = null;
        }
      }
    }
    _ticketDevice = p.getString(_kTicketDevice) ?? '';
    _ticketExpiresAt = p.getInt(_kTicketExpiry) ?? 0;
    forceRelay = p.getBool(_kForceRelay) ?? false;
    hostPort = p.getInt(_kPort) ?? 47800;
    defaultQuality = p.getInt(_kDefaultQuality) ?? 1;
    notifyListeners();
  }

  Future<void> _save() async {
    final p = await SharedPreferences.getInstance();
    await p.setString(_kRelay, relayServer);
    await _saveSecret(p, _kRelayKey, relayKey);
    await p.setBool(_kForceRelay, forceRelay);
    await p.setString(_kAccountServer, accountServer);
    await p.setString(_kAccountEmail, accountEmail);
    await p.setString(_kAccountPlan, accountPlan);
    await p.setBool(_kAccountEnabled, accountEnabled);
    await _saveSecret(p, _kAccountToken, accountToken);
    await p.setInt(_kPort, hostPort);
    await p.setInt(_kDefaultQuality, defaultQuality);
  }

  /// Writes [value] as a keystore blob. A changed secret must never silently
  /// keep the previous blob: when encryption is unavailable the entry is
  /// removed rather than left stale.
  Future<void> _saveSecret(
    SharedPreferences p,
    String key,
    String value,
  ) async {
    if (value.isEmpty) {
      await p.remove(key);
      return;
    }
    final blob = await cipher.encrypt(value);
    if (blob != null) {
      await p.setString(key, blob);
    } else {
      await p.remove(key);
    }
  }

  /// Cached signed ticket for [deviceId], or null when absent, issued for a
  /// different device or already expired. [ttlSecs] is the remaining lifetime.
  ({Uint8List bytes, int ttlSecs})? cachedTicket(String deviceId) {
    final bytes = _ticketBytes;
    if (bytes == null || bytes.isEmpty || _ticketDevice != deviceId) {
      return null;
    }
    final now = DateTime.now().millisecondsSinceEpoch ~/ 1000;
    if (_ticketExpiresAt <= now) return null;
    return (bytes: bytes, ttlSecs: _ticketExpiresAt - now);
  }

  /// Stores the signed ticket for a cold start. The ticket is a bearer
  /// credential, so it goes through the same keystore cipher as the account
  /// token; a cipher failure drops it instead of writing it raw.
  Future<void> cacheTicket(
    String deviceId,
    Uint8List bytes,
    int ttlSecs,
  ) async {
    if (deviceId.isEmpty || bytes.isEmpty) return;
    final now = DateTime.now().millisecondsSinceEpoch ~/ 1000;
    final expires = now + (ttlSecs > 0 ? ttlSecs : 3600);
    final p = await SharedPreferences.getInstance();
    final blob = await cipher.encrypt(base64Encode(bytes));
    if (blob == null) {
      await _clearTicket(p);
      return;
    }
    _ticketBytes = Uint8List.fromList(bytes);
    _ticketDevice = deviceId;
    _ticketExpiresAt = expires;
    await p.setString(_kTicket, blob);
    await p.setString(_kTicketDevice, deviceId);
    await p.setInt(_kTicketExpiry, expires);
  }

  Future<void> _clearTicket([SharedPreferences? prefs]) async {
    _ticketBytes = null;
    _ticketDevice = '';
    _ticketExpiresAt = 0;
    final p = prefs ?? await SharedPreferences.getInstance();
    await p.remove(_kTicket);
    await p.remove(_kTicketDevice);
    await p.remove(_kTicketExpiry);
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

  Future<void> setAccountLogin(
    String server,
    String email,
    String token,
    String plan,
  ) async {
    accountServer = server.trim();
    accountEmail = email.trim();
    accountToken = token;
    accountPlan = plan;
    accountEnabled = true;
    // A ticket is bound to the account session that requested it; a new login
    // (or a re-login) must fetch a fresh one.
    await _clearTicket();
    await _save();
    notifyListeners();
  }

  /// Turns the optional account feature on or off. Turning it off drops the
  /// token and the cached ticket locally; the server-side token expires on its
  /// own, so the switch never blocks on the network.
  Future<void> setAccountEnabled(bool v) async {
    if (accountEnabled == v) return;
    accountEnabled = v;
    if (!v) {
      accountToken = '';
      accountPlan = '';
      await _clearTicket();
    }
    await _save();
    notifyListeners();
  }

  Future<void> clearAccount() async {
    accountToken = '';
    accountPlan = '';
    await _clearTicket();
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
