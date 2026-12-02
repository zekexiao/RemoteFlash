import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/settings_store.dart';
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

  SettingsStore newStore() => SettingsStore(cipher: FakeCipher());

  test('load uses defaults when no settings were stored', () async {
    final store = newStore();

    await store.load();

    expect(store.relayServer, '');
    expect(store.relayKey, '');
    expect(store.accountToken, '');
    expect(store.forceRelay, isFalse);
    expect(store.hostPort, 47800);
    expect(store.defaultQuality, 1);
    expect(store.recents, isEmpty);
  });

  test('setters persist values across a reload', () async {
    final store = newStore();
    await store.load();

    await store.setRelayServer(' relay.example.com:47810 ');
    await store.setForceRelay(true);
    await store.setHostPort(50000);
    await store.setDefaultQuality(2);

    final reloaded = newStore();
    await reloaded.load();

    expect(reloaded.relayServer, 'relay.example.com:47810');
    expect(reloaded.forceRelay, isTrue);
    expect(reloaded.hostPort, 50000);
    expect(reloaded.defaultQuality, 2);
  });

  test('recordConnection dedupes by target and keeps the newest first', () async {
    final store = newStore();
    await store.load();

    await store.recordConnection('host-a', 'first');
    await store.recordConnection('host-b', 'second');
    await store.recordConnection('host-a', 'updated');

    expect(store.recents.map((e) => e.target), ['host-a', 'host-b']);
    expect(store.recents.first.password, 'updated');

    final reloaded = newStore();
    await reloaded.load();
    expect(reloaded.recents.map((e) => e.target), ['host-a', 'host-b']);
    expect(reloaded.recents.first.password, 'updated');
  });

  test('recordConnection ignores blank targets and caps history at eight entries', () async {
    final store = newStore();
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
    final store = newStore();
    await store.load();
    await store.recordConnection('host-a', 'pw-a');
    await store.recordConnection('host-b', 'pw-b');

    await store.removeRecent('host-a');

    expect(store.recents.map((e) => e.target), ['host-b']);
  });

  test('stored recents contain neither plaintext passwords nor a password key', () async {
    final store = newStore();
    await store.load();
    await store.recordConnection('host-a', 'secret-pw');

    final p = await SharedPreferences.getInstance();
    final raw = p.getString('recent_connections')!;
    expect(raw.contains('secret-pw'), isFalse);
    expect(raw.contains('"password"'), isFalse);

    // ...yet the password round-trips back into memory.
    final reloaded = newStore();
    await reloaded.load();
    expect(reloaded.recents.first.password, 'secret-pw');
  });

  test('legacy plaintext entries migrate to encrypted blobs on load', () async {
    SharedPreferences.setMockInitialValues({
      'recent_connections': jsonEncode([
        {'target': 'host-legacy', 'password': 'legacy-pw', 'lastAt': 1},
      ]),
    });
    final store = newStore();

    await store.load();

    expect(store.recents.first.password, 'legacy-pw');
    final p = await SharedPreferences.getInstance();
    final raw = p.getString('recent_connections')!;
    expect(raw.contains('legacy-pw'), isFalse);
    expect(raw.contains('"password"'), isFalse);
  });

  test('a cipher that cannot encrypt drops the password but keeps the target', () async {
    final store = SettingsStore(cipher: NullCipher());
    await store.load();
    await store.recordConnection('host-a', 'secret-pw');

    final reloaded = SettingsStore(cipher: NullCipher());
    await reloaded.load();

    expect(reloaded.recents.first.target, 'host-a');
    expect(reloaded.recents.first.password, '');
  });
}
