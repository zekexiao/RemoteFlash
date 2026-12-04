// Device records: the Android counterpart of control/device_model.cpp.
//
// A device is a remote machine the user connects to: target (9-digit device ID
// or IP address), an optional display name, the saved password, one group and
// a note. Every connect appends a timestamp; the session page hands the
// duration back when the session ends.
//
// Connecting records the target (keyed by target+isId) but does not make it a
// managed device: only an explicit add (devices page dialog or the recent
// row's add action) sets the managed flag. The devices page lists managed
// entries only, so ad-hoc connections do not pile up as ungrouped devices;
// the archive still keeps their history for the home recent list.
//
// Passwords are never written in plaintext: each record persists an encrypted
// 'pw' blob through the platform keystore. When the cipher is unavailable the
// password is dropped instead of being stored raw.
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'password_cipher.dart';

class DeviceRecord {
  final String key;
  final String target;
  final bool isId;

  /// User-given name; may be empty.
  String name;
  String password;
  String group;
  String note;

  /// Explicitly added to device management (listed on the devices page).
  bool managed;

  /// Connection timestamps in milliseconds, most recent first.
  final List<int> connections;

  /// Session durations in seconds, aligned with [connections]; 0 = unknown.
  final List<int> durations;

  DeviceRecord({
    required this.key,
    required this.target,
    required this.isId,
    this.name = '',
    this.password = '',
    this.group = '',
    this.note = '',
    this.managed = false,
    List<int>? connections,
    List<int>? durations,
  }) : connections = connections ?? <int>[],
       durations = durations ?? <int>[];

  /// User name when present, otherwise the grouped 3-3-3 device ID, otherwise
  /// the bare address. Same rule as the desktop control center.
  String get displayName {
    if (name.isNotEmpty) return name;
    if (isId && target.length == 9) {
      return '${target.substring(0, 3)} ${target.substring(3, 6)} ${target.substring(6)}';
    }
    return target;
  }

  int get connectCount => connections.length;

  String get time =>
      connections.isEmpty ? '' : formatDeviceTime(connections.first);

  /// Formatted connection timestamps (with duration when known), newest first.
  List<String> get times {
    final out = <String>[];
    for (var i = 0; i < connections.length; i++) {
      final secs = i < durations.length ? durations[i] : 0;
      out.add(formatConnection(connections[i], secs));
    }
    return out;
  }
}

/// "今天 09:12" / "昨天 09:12" / "2026-12-02 09:12"; blank for a zero stamp.
String formatDeviceTime(int ms) {
  if (ms <= 0) return '';
  final t = DateTime.fromMillisecondsSinceEpoch(ms);
  final now = DateTime.now();
  final today = DateTime(now.year, now.month, now.day);
  final day = DateTime(t.year, t.month, t.day);
  final hm =
      '${t.hour.toString().padLeft(2, '0')}:${t.minute.toString().padLeft(2, '0')}';
  if (day == today) return '今天 $hm';
  if (today.difference(day).inDays == 1) return '昨天 $hm';
  return '${t.year}-${t.month.toString().padLeft(2, '0')}-'
      '${t.day.toString().padLeft(2, '0')} $hm';
}

String formatConnection(int ms, int secs) {
  var text = formatDeviceTime(ms);
  if (secs >= 60) {
    text += ' · ${secs ~/ 60} 分钟';
  } else if (secs > 0) {
    text += ' · 不到 1 分钟';
  }
  return text;
}

class DeviceStore extends ChangeNotifier {
  static const _kDevices = 'devices';
  static const _kLegacyRecents = 'recent_connections';
  static const maxConnections = 50;

  final PasswordCipher cipher;

  DeviceStore({PasswordCipher? cipher}) : cipher = cipher ?? KeystoreCipher();

  /// Most recently connected first.
  List<DeviceRecord> devices = [];
  List<String> groups = [];

  int get count => devices.length;

  int get managedCount => devices.where((d) => d.managed).length;

  List<DeviceRecord> get managed =>
      devices.where((d) => d.managed).toList(growable: false);

  DeviceRecord? byKey(String key) {
    for (final d in devices) {
      if (d.key == key) return d;
    }
    return null;
  }

  static String makeKey(String target, bool isId) =>
      '${isId ? 'id' : 'ip'}:$target';

  /// True when the input is a 9-digit device ID, ignoring the 3-3-3 spacing
  /// the UI presents.
  static bool isDeviceId(String input) =>
      RegExp(r'^\d{9}$').hasMatch(input.replaceAll(RegExp(r'\s+'), ''));

  /// Device IDs are stored compact so the same machine keys one record
  /// wherever it was typed; addresses keep their text.
  static String normalizeTarget(String input) {
    final trimmed = input.trim();
    final compact = trimmed.replaceAll(RegExp(r'\s+'), '');
    return RegExp(r'^\d{9}$').hasMatch(compact) ? compact : trimmed;
  }

  Future<void> load() async {
    final p = await SharedPreferences.getInstance();
    final raw = p.getString(_kDevices);
    if (raw == null || raw.isEmpty) {
      await _migrateLegacy(p);
      return;
    }
    try {
      final root = jsonDecode(raw) as Map<String, dynamic>;
      groups = (root['groups'] as List<dynamic>? ?? const [])
          .map((e) => e.toString())
          .toList();
      final loaded = <DeviceRecord>[];
      for (final entry in root['devices'] as List<dynamic>? ?? const []) {
        final j = entry as Map<String, dynamic>;
        final target = j['target'] as String? ?? '';
        if (target.isEmpty) continue;
        final isId = j['isId'] as bool? ?? false;
        var password = '';
        final blob = j['pw'] as String?;
        if (blob != null && blob.isNotEmpty) {
          password = await cipher.decrypt(blob) ?? '';
        }
        final d = DeviceRecord(
          key: makeKey(target, isId),
          target: target,
          isId: isId,
          name: j['name'] as String? ?? '',
          password: password,
          group: j['group'] as String? ?? '',
          note: j['note'] as String? ?? '',
          managed: j['managed'] as bool? ?? false,
          connections: (j['connections'] as List<dynamic>? ?? const [])
              .map((v) => (v as num).toInt())
              .toList(),
          durations: (j['durations'] as List<dynamic>? ?? const [])
              .map((v) => (v as num).toInt())
              .toList(),
        );
        _alignDurations(d);
        loaded.add(d);
      }
      devices = loaded;
    } catch (_) {
      // A corrupt document must not brick the app: start clean and let the
      // next connect overwrite it.
      devices = [];
      groups = [];
    }
    notifyListeners();
  }

  /// Old Android builds kept a flat 'recent_connections' list. Import those
  /// entries as unmanaged history so an upgrade keeps the saved addresses and
  /// passwords, then drop the legacy key.
  Future<void> _migrateLegacy(SharedPreferences p) async {
    final raw = p.getString(_kLegacyRecents);
    if (raw == null || raw.isEmpty) return;
    final migrated = <DeviceRecord>[];
    try {
      for (final entry in jsonDecode(raw) as List<dynamic>) {
        final j = entry as Map<String, dynamic>;
        final rawTarget = (j['target'] as String? ?? '').trim();
        if (rawTarget.isEmpty) continue;
        final target = normalizeTarget(rawTarget);
        final isId = isDeviceId(rawTarget);
        var password = '';
        final blob = j['pw'] as String?;
        if (blob != null && blob.isNotEmpty) {
          password = await cipher.decrypt(blob) ?? '';
        } else if (j['password'] is String) {
          password = j['password'] as String;
        }
        final at = (j['lastAt'] as num?)?.toInt() ?? 0;
        migrated.add(
          DeviceRecord(
            key: makeKey(target, isId),
            target: target,
            isId: isId,
            password: password,
            connections: at > 0 ? <int>[at] : <int>[],
            durations: at > 0 ? <int>[0] : <int>[],
          ),
        );
      }
    } catch (_) {
      return;
    }
    if (migrated.isEmpty) return;
    devices = migrated;
    await _save();
    await p.remove(_kLegacyRecents);
    notifyListeners();
  }

  Future<void> _save() async {
    final p = await SharedPreferences.getInstance();
    final encoded = <Map<String, dynamic>>[];
    for (final d in devices) {
      final j = <String, dynamic>{
        'name': d.name,
        'target': d.target,
        'isId': d.isId,
        'group': d.group,
        'note': d.note,
        'managed': d.managed,
        'connections': d.connections,
        'durations': d.durations,
      };
      j['pw'] = d.password.isEmpty
          ? ''
          : (await cipher.encrypt(d.password) ?? '');
      encoded.add(j);
    }
    await p.setString(
      _kDevices,
      jsonEncode({'devices': encoded, 'groups': groups}),
    );
  }

  static void _alignDurations(DeviceRecord d) {
    while (d.durations.length < d.connections.length) {
      d.durations.add(0);
    }
    while (d.durations.length > d.connections.length) {
      d.durations.removeLast();
    }
  }

  /// Records a connection attempt: bumps the timestamp, keeps the newest
  /// non-empty password, moves the record to the top and trims old history.
  Future<void> touch(String target, String password, bool isId) async {
    final t = target.trim();
    if (t.isEmpty) return;
    final key = makeKey(t, isId);
    final now = DateTime.now().millisecondsSinceEpoch;
    final index = devices.indexWhere((d) => d.key == key);
    if (index < 0) {
      devices.insert(
        0,
        DeviceRecord(
          key: key,
          target: t,
          isId: isId,
          password: password,
          connections: <int>[now],
          durations: <int>[0],
        ),
      );
    } else {
      final d = devices[index];
      d.connections.insert(0, now);
      d.durations.insert(0, 0);
      while (d.connections.length > maxConnections) {
        d.connections.removeLast();
        if (d.durations.length > d.connections.length) d.durations.removeLast();
      }
      _alignDurations(d);
      if (password.isNotEmpty) d.password = password;
      if (index != 0) devices.insert(0, devices.removeAt(index));
    }
    await _save();
    notifyListeners();
  }

  /// Adds (or promotes) a managed device. Re-adding an existing target keeps
  /// its connection history and updates the editable fields.
  Future<void> addDevice({
    required String name,
    required String target,
    required bool isId,
    required String password,
    required String group,
    required String note,
  }) async {
    final t = target.trim();
    if (t.isEmpty) return;
    final key = makeKey(t, isId);
    final index = devices.indexWhere((d) => d.key == key);
    if (index >= 0) {
      final d = devices[index];
      d.name = name;
      d.password = password;
      d.group = group;
      d.note = note;
      d.managed = true;
    } else {
      devices.insert(
        0,
        DeviceRecord(
          key: key,
          target: t,
          isId: isId,
          name: name,
          password: password,
          group: group,
          note: note,
          managed: true,
        ),
      );
    }
    await _save();
    notifyListeners();
  }

  /// Promotes an existing recent connection without touching the name, group
  /// or note the user may already have set.
  Future<void> manage(String target, bool isId) async {
    final d = byKey(makeKey(target.trim(), isId));
    if (d == null) {
      await addDevice(
        name: '',
        target: target,
        isId: isId,
        password: '',
        group: '',
        note: '',
      );
      return;
    }
    if (d.managed) return;
    d.managed = true;
    await _save();
    notifyListeners();
  }

  Future<void> updateDevice(
    String key, {
    required String name,
    required String password,
    required String group,
    required String note,
  }) async {
    final d = byKey(key);
    if (d == null) return;
    d.name = name;
    d.password = password;
    d.group = group;
    d.note = note;
    d.managed = true;
    await _save();
    notifyListeners();
  }

  Future<void> removeDevice(String key) async {
    final index = devices.indexWhere((d) => d.key == key);
    if (index < 0) return;
    devices.removeAt(index);
    await _save();
    notifyListeners();
  }

  /// Fills in the duration of the most recent connection of [key].
  Future<void> recordDuration(String key, int secs) async {
    final d = byKey(key);
    if (d == null || d.connections.isEmpty) return;
    _alignDurations(d);
    d.durations[0] = secs < 0 ? 0 : secs;
    await _save();
    notifyListeners();
  }

  // ---- groups ----

  Future<void> addGroup(String name) async {
    final trimmed = name.trim();
    if (trimmed.isEmpty || groups.contains(trimmed)) return;
    groups.add(trimmed);
    groups.sort();
    await _save();
    notifyListeners();
  }

  Future<void> renameGroup(String from, String to) async {
    final trimmed = to.trim();
    final index = groups.indexOf(from);
    if (index < 0 || trimmed.isEmpty || groups.contains(trimmed)) return;
    groups[index] = trimmed;
    groups.sort();
    for (final d in devices) {
      if (d.group == from) d.group = trimmed;
    }
    await _save();
    notifyListeners();
  }

  /// Devices in a deleted group fall back to ungrouped.
  Future<void> removeGroup(String name) async {
    if (!groups.remove(name)) return;
    for (final d in devices) {
      if (d.group == name) d.group = '';
    }
    await _save();
    notifyListeners();
  }

  int groupCount(String group) =>
      devices.where((d) => d.managed && d.group == group).length;

  int get ungroupedCount => devices
      .where((d) => d.managed && (d.group.isEmpty || !groups.contains(d.group)))
      .length;
}
