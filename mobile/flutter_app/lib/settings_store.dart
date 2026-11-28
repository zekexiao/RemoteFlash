// Persistent app settings and recent-connection history, backed by
// shared_preferences. Kept deliberately flat: the mobile client has a small
// fixed set of tunables, so a typed wrapper beats a generic key-value bag.
import 'dart:convert';
import 'package:flutter/foundation.dart';
import 'package:shared_preferences/shared_preferences.dart';

class RecentConnection {
  final String target; // device id or host address, as typed
  final String password;
  final int lastAtMs;

  const RecentConnection({required this.target, required this.password, required this.lastAtMs});

  Map<String, dynamic> toJson() => {'target': target, 'password': password, 'lastAt': lastAtMs};

  factory RecentConnection.fromJson(Map<String, dynamic> j) => RecentConnection(
        target: j['target'] as String? ?? '',
        password: j['password'] as String? ?? '',
        lastAtMs: j['lastAt'] as int? ?? 0,
      );
}

class SettingsStore extends ChangeNotifier {
  static const _kRelay = 'relay_server';
  static const _kForceRelay = 'force_relay';
  static const _kPort = 'host_port';
  static const _kDefaultQuality = 'default_quality'; // 0=省流 1=均衡 2=原画
  static const _kRecents = 'recent_connections';
  static const _maxRecents = 8;

  String relayServer = '';
  bool forceRelay = false;
  int hostPort = 47800;
  int defaultQuality = 1;
  List<RecentConnection> recents = [];

  Future<void> load() async {
    final p = await SharedPreferences.getInstance();
    relayServer = p.getString(_kRelay) ?? '';
    forceRelay = p.getBool(_kForceRelay) ?? false;
    hostPort = p.getInt(_kPort) ?? 47800;
    defaultQuality = p.getInt(_kDefaultQuality) ?? 1;
    final raw = p.getString(_kRecents);
    if (raw != null && raw.isNotEmpty) {
      try {
        recents = (jsonDecode(raw) as List)
            .map((e) => RecentConnection.fromJson(e as Map<String, dynamic>))
            .toList();
      } catch (_) {
        recents = [];
      }
    }
    notifyListeners();
  }

  Future<void> _save() async {
    final p = await SharedPreferences.getInstance();
    await p.setString(_kRelay, relayServer);
    await p.setBool(_kForceRelay, forceRelay);
    await p.setInt(_kPort, hostPort);
    await p.setInt(_kDefaultQuality, defaultQuality);
    await p.setString(_kRecents, jsonEncode(recents.map((e) => e.toJson()).toList()));
  }

  Future<void> setRelayServer(String v) async {
    relayServer = v.trim();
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
