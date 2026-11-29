import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/settings_store.dart';
import 'package:shared_preferences/shared_preferences.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  setUp(() {
    SharedPreferences.setMockInitialValues({});
  });

  test('load uses defaults when no settings were stored', () async {
    final store = SettingsStore();

    await store.load();

    expect(store.relayServer, '');
    expect(store.forceRelay, isFalse);
    expect(store.hostPort, 47800);
    expect(store.defaultQuality, 1);
    expect(store.recents, isEmpty);
  });

  test('setters persist values across a reload', () async {
    final store = SettingsStore();
    await store.load();

    await store.setRelayServer(' relay.example.com:47810 ');
    await store.setForceRelay(true);
    await store.setHostPort(50000);
    await store.setDefaultQuality(2);

    final reloaded = SettingsStore();
    await reloaded.load();

    expect(reloaded.relayServer, 'relay.example.com:47810');
    expect(reloaded.forceRelay, isTrue);
    expect(reloaded.hostPort, 50000);
    expect(reloaded.defaultQuality, 2);
  });

  test('recordConnection dedupes by target and keeps the newest first', () async {
    final store = SettingsStore();
    await store.load();

    await store.recordConnection('host-a', 'first');
    await store.recordConnection('host-b', 'second');
    await store.recordConnection('host-a', 'updated');

    expect(store.recents.map((e) => e.target), ['host-a', 'host-b']);
    expect(store.recents.first.password, 'updated');

    final reloaded = SettingsStore();
    await reloaded.load();
    expect(reloaded.recents.map((e) => e.target), ['host-a', 'host-b']);
    expect(reloaded.recents.first.password, 'updated');
  });

  test('recordConnection ignores blank targets and caps history at eight entries', () async {
    final store = SettingsStore();
    await store.load();

    await store.recordConnection('   ', 'ignored');
    expect(store.recents, isEmpty);

    for (var i = 0; i < 10; i++) {
      await store.recordConnection('host-$i', 'pw');
    }

    expect(store.recents, hasLength(8));
    expect(store.recents.first.target, 'host-9');
    expect(store.recents.last.target, 'host-2');
  });

  test('removeRecent deletes only the requested target', () async {
    final store = SettingsStore();
    await store.load();
    await store.recordConnection('host-a', 'pw-a');
    await store.recordConnection('host-b', 'pw-b');

    await store.removeRecent('host-a');

    expect(store.recents.map((e) => e.target), ['host-b']);
  });
}
