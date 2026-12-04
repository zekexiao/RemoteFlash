import 'dart:convert';
import 'dart:typed_data';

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

class FailingCipher extends FakeCipher {
  bool fail = false;

  @override
  Future<String?> encrypt(String plain) async =>
      fail ? null : super.encrypt(plain);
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
    expect(store.accountEnabled, isFalse);
    expect(store.forceRelay, isFalse);
    expect(store.hostPort, 47800);
    expect(store.defaultQuality, 1);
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

  test('secrets round-trip encrypted and never persist in plaintext', () async {
    final store = newStore();
    await store.load();
    await store.setRelayKey('relay-secret');
    await store.setAccountLogin(
      'https://acc.example.com',
      'a@b.c',
      'token-secret',
      'pro',
    );

    final p = await SharedPreferences.getInstance();
    final relayRaw = p.getString('relay_key')!;
    final tokenRaw = p.getString('account_token')!;
    expect(relayRaw.contains('relay-secret'), isFalse);
    expect(tokenRaw.contains('token-secret'), isFalse);

    final reloaded = newStore();
    await reloaded.load();
    expect(reloaded.relayKey, 'relay-secret');
    expect(reloaded.accountToken, 'token-secret');
    expect(reloaded.accountEmail, 'a@b.c');
    expect(reloaded.accountPlan, 'pro');

    await reloaded.clearAccount();
    expect(reloaded.accountToken, '');
    final cleared = newStore();
    await cleared.load();
    expect(cleared.accountToken, '');
  });

  test(
    'a cipher failure removes the previous secret instead of keeping it',
    () async {
      final cipher = FailingCipher();
      final store = SettingsStore(cipher: cipher);
      await store.load();
      await store.setRelayKey('old-secret');
      var p = await SharedPreferences.getInstance();
      expect(p.getString('relay_key'), isNotNull);

      cipher.fail = true;
      await store.setRelayKey('new-secret');
      p = await SharedPreferences.getInstance();
      expect(p.getString('relay_key'), isNull);

      final reloaded = newStore();
      await reloaded.load();
      expect(reloaded.relayKey, '');
    },
  );

  test(
    'the account switch clears the session and stays off across reloads',
    () async {
      final store = newStore();
      await store.load();
      await store.setAccountLogin(
        'https://acc.example.com',
        'a@b.c',
        'token-secret',
        'pro',
      );
      expect(store.accountEnabled, isTrue);
      await store.cacheTicket(
        '123456789',
        Uint8List.fromList([1, 2, 3, 4]),
        3600,
      );

      await store.setAccountEnabled(false);
      expect(store.accountEnabled, isFalse);
      expect(store.accountToken, '');
      expect(store.cachedTicket('123456789'), isNull);

      final reloaded = newStore();
      await reloaded.load();
      expect(reloaded.accountEnabled, isFalse);
      expect(reloaded.accountToken, '');
    },
  );

  test('accounts saved before the switch existed load as enabled', () async {
    final tokenBlob = await FakeCipher().encrypt('legacy-token');
    SharedPreferences.setMockInitialValues({
      'account_server': 'https://acc.example.com',
      'account_email': 'a@b.c',
      'account_token': tokenBlob!,
    });

    final store = newStore();
    await store.load();

    expect(store.accountEnabled, isTrue);
    expect(store.accountToken, 'legacy-token');
  });

  test(
    'tickets round-trip encrypted, stay device-bound and clear on logout',
    () async {
      final store = newStore();
      await store.load();
      final bytes = Uint8List.fromList([1, 2, 3, 4]);
      await store.cacheTicket('123456789', bytes, 3600);

      final p = await SharedPreferences.getInstance();
      final raw = p.getString('account_ticket')!;
      expect(raw.contains(base64Encode(bytes)), isFalse);

      final reloaded = newStore();
      await reloaded.load();
      expect(reloaded.cachedTicket('123456789')!.bytes, bytes);
      expect(reloaded.cachedTicket('987654321'), isNull);

      await reloaded.clearAccount();
      final cleared = newStore();
      await cleared.load();
      expect(cleared.cachedTicket('123456789'), isNull);
    },
  );
}
