import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/device_store.dart';
import 'package:remoteflash_flutter/password_cipher.dart';
import 'package:shared_preferences/shared_preferences.dart';

// Deterministic test cipher: base64 of the reversed string, '!' prefixed so
// blobs can never collide with plaintext.
class FakeCipher implements PasswordCipher {
  @override
  Future<String?> encrypt(String plain) async =>
      '!${base64Encode(utf8.encode(String.fromCharCodes(plain.runes.toList().reversed)))}';

  @override
  Future<String?> decrypt(String blob) async {
    if (!blob.startsWith('!')) return null;
    final reversed = utf8.decode(base64Decode(blob.substring(1)));
    return String.fromCharCodes(reversed.runes.toList().reversed);
  }
}

class NullCipher implements PasswordCipher {
  @override
  Future<String?> encrypt(String plain) async => null;

  @override
  Future<String?> decrypt(String blob) async => null;
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  setUp(() {
    SharedPreferences.setMockInitialValues({});
  });

  Future<DeviceStore> newStore() async {
    final store = DeviceStore(cipher: FakeCipher());
    await store.load();
    return store;
  }

  test('load starts empty when nothing was stored', () async {
    final store = await newStore();

    expect(store.devices, isEmpty);
    expect(store.groups, isEmpty);
    expect(store.managedCount, 0);
  });

  test(
    'touch dedupes by target, keeps the newest password and orders by recency',
    () async {
      final store = await newStore();

      await store.touch('host-a', 'first', false);
      await store.touch('host-b', 'second', false);
      await store.touch('host-a', 'updated', false);

      expect(store.devices.map((d) => d.target), ['host-a', 'host-b']);
      expect(store.devices.first.password, 'updated');
      expect(store.devices.first.connectCount, 2);

      final reloaded = await newStore();
      expect(reloaded.devices.map((d) => d.target), ['host-a', 'host-b']);
      expect(reloaded.devices.first.password, 'updated');
    },
  );

  test(
    'touch ignores blank targets and caps history at fifty entries',
    () async {
      final store = await newStore();

      await store.touch('   ', 'ignored', false);
      expect(store.devices, isEmpty);

      for (var i = 0; i < 60; i++) {
        await store.touch('host', 'pw', false);
      }

      expect(store.devices.single.connectCount, DeviceStore.maxConnections);
      expect(
        store.devices.single.durations,
        hasLength(DeviceStore.maxConnections),
      );
    },
  );

  test('touching a target does not make it a managed device', () async {
    final store = await newStore();

    await store.touch('host-a', 'pw', false);
    expect(store.managedCount, 0);

    await store.manage('host-a', false);
    expect(store.managedCount, 1);
    expect(store.devices.single.managed, isTrue);

    // Managing twice is a no-op.
    await store.manage('host-a', false);
    expect(store.managedCount, 1);
  });

  test(
    'addDevice stores name, group, note and promotes existing history',
    () async {
      final store = await newStore();

      await store.touch('482916305', 'old', true);
      await store.addDevice(
        name: '办公室',
        target: '482916305',
        isId: true,
        password: 'new',
        group: '工作',
        note: '二楼',
      );

      final d = store.devices.single;
      expect(d.managed, isTrue);
      expect(d.name, '办公室');
      expect(d.displayName, '办公室');
      expect(d.group, '工作');
      expect(d.note, '二楼');
      expect(d.password, 'new');
      // The connection timestamp survives the promotion.
      expect(d.connectCount, 1);

      await store.addDevice(
        name: '',
        target: '10.0.0.5',
        isId: false,
        password: '',
        group: '',
        note: '',
      );
      expect(store.devices.first.target, '10.0.0.5');
      expect(store.devices.first.displayName, '10.0.0.5');
    },
  );

  test(
    'updateDevice edits fields and removeDevice deletes the record',
    () async {
      final store = await newStore();
      await store.addDevice(
        name: '旧名',
        target: '482916305',
        isId: true,
        password: 'pw',
        group: '',
        note: '',
      );
      final key = store.devices.single.key;

      await store.updateDevice(
        key,
        name: '新名',
        password: 'pw2',
        group: '家',
        note: '备注',
      );
      expect(store.devices.single.name, '新名');
      expect(store.devices.single.group, '家');
      expect(store.devices.single.note, '备注');
      expect(store.devices.single.password, 'pw2');

      await store.removeDevice(key);
      expect(store.devices, isEmpty);
    },
  );

  test(
    'recordDuration fills the newest connection and survives a reload',
    () async {
      final store = await newStore();
      await store.touch('host-a', 'pw', false);

      await store.recordDuration(DeviceStore.makeKey('host-a', false), 125);

      expect(store.devices.single.durations.first, 125);
      expect(store.devices.single.times.first, contains('2 分钟'));

      final reloaded = await newStore();
      expect(reloaded.devices.single.durations.first, 125);
    },
  );

  test('groups rename and delete update devices and counts', () async {
    final store = await newStore();
    await store.addGroup('工作');
    await store.addDevice(
      name: 'A',
      target: '1.1.1.1',
      isId: false,
      password: '',
      group: '工作',
      note: '',
    );
    await store.addDevice(
      name: 'B',
      target: '2.2.2.2',
      isId: false,
      password: '',
      group: '',
      note: '',
    );

    expect(store.groupCount('工作'), 1);
    expect(store.ungroupedCount, 1);

    await store.renameGroup('工作', '公司');
    expect(store.groups, ['公司']);
    expect(store.devices.firstWhere((d) => d.target == '1.1.1.1').group, '公司');
    expect(store.groupCount('公司'), 1);

    // Renaming onto an existing name is refused.
    await store.addGroup('家');
    await store.renameGroup('公司', '家');
    expect(store.groups, ['公司', '家']);

    await store.removeGroup('公司');
    expect(store.groups, ['家']);
    expect(store.devices.firstWhere((d) => d.target == '1.1.1.1').group, '');
    expect(store.ungroupedCount, 2);
  });

  test(
    'stored devices contain neither plaintext passwords nor a password key',
    () async {
      final store = await newStore();
      await store.touch('host-a', 'secret-pw', false);

      final p = await SharedPreferences.getInstance();
      final raw = p.getString('devices')!;
      expect(raw.contains('secret-pw'), isFalse);
      expect(raw.contains('"password"'), isFalse);

      final reloaded = await newStore();
      expect(reloaded.devices.single.password, 'secret-pw');
    },
  );

  test('legacy recent connections migrate to unmanaged devices', () async {
    SharedPreferences.setMockInitialValues({
      'recent_connections': jsonEncode([
        {
          'target': '482 916 305',
          'password': 'legacy-pw',
          'lastAt': 1700000000000,
        },
        {'target': '10.0.0.9', 'lastAt': 1700000001000},
      ]),
    });
    final store = DeviceStore(cipher: FakeCipher());

    await store.load();

    expect(store.devices, hasLength(2));
    final id = store.devices.firstWhere((d) => d.isId);
    expect(id.target, '482916305');
    expect(id.password, 'legacy-pw');
    expect(id.managed, isFalse);
    expect(id.connectCount, 1);

    final p = await SharedPreferences.getInstance();
    expect(p.getString('recent_connections'), isNull);
    final raw = p.getString('devices')!;
    expect(raw.contains('legacy-pw'), isFalse);

    final reloaded = DeviceStore(cipher: FakeCipher());
    await reloaded.load();
    expect(reloaded.devices.firstWhere((d) => d.isId).password, 'legacy-pw');
  });

  test(
    'a cipher that cannot encrypt drops the password but keeps the record',
    () async {
      final store = DeviceStore(cipher: NullCipher());
      await store.load();
      await store.touch('host-a', 'secret-pw', false);

      final reloaded = DeviceStore(cipher: NullCipher());
      await reloaded.load();

      expect(reloaded.devices.single.target, 'host-a');
      expect(reloaded.devices.single.password, '');
    },
  );

  test('device ids are normalized and shown in 3-3-3 form', () async {
    expect(DeviceStore.isDeviceId('482 916 305'), isTrue);
    expect(DeviceStore.isDeviceId('482916305'), isTrue);
    expect(DeviceStore.isDeviceId('10.0.0.5'), isFalse);
    expect(DeviceStore.normalizeTarget(' 482 916 305 '), '482916305');
    expect(DeviceStore.normalizeTarget(' 10.0.0.5 '), '10.0.0.5');
    expect(DeviceStore.makeKey('482916305', true), 'id:482916305');
    expect(DeviceStore.makeKey('10.0.0.5', false), 'ip:10.0.0.5');

    final store = await newStore();
    await store.touch('482916305', '', true);
    expect(store.devices.single.displayName, '482 916 305');
  });
}
