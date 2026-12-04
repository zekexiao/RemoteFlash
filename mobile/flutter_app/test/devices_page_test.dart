import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/device_store.dart';
import 'package:remoteflash_flutter/devices_page.dart';
import 'package:remoteflash_flutter/password_cipher.dart';
import 'package:shared_preferences/shared_preferences.dart';

class FakeCipher implements PasswordCipher {
  @override
  Future<String?> encrypt(String plain) async =>
      '!${base64Encode(utf8.encode(plain))}';

  @override
  Future<String?> decrypt(String blob) async {
    if (!blob.startsWith('!')) return null;
    return utf8.decode(base64Decode(blob.substring(1)));
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  setUp(() {
    SharedPreferences.setMockInitialValues({});
  });

  Future<DeviceStore> pumpPage(WidgetTester tester) async {
    final store = DeviceStore(cipher: FakeCipher());
    await store.load();
    await tester.pumpWidget(
      MaterialApp(
        home: Scaffold(
          body: SizedBox(
            width: 420,
            height: 800,
            child: DevicesPage(store: store, onConnect: (_, _) {}),
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    return store;
  }

  testWidgets('empty state offers both add paths', (tester) async {
    await pumpPage(tester);

    expect(find.text('还没有添加设备'), findsOneWidget);
    expect(find.text('0 台'), findsOneWidget);
  });

  testWidgets('adding a device through the dialog lists it', (tester) async {
    final store = await pumpPage(tester);

    await tester.tap(find.text('+ 添加设备'));
    await tester.pumpAndSettle();
    expect(find.text('添加设备'), findsOneWidget);

    // Fields in tree order: page search, dialog name, target, password, note.
    final fields = find.byType(TextField);
    await tester.enterText(fields.at(1), '办公室');
    await tester.enterText(fields.at(2), '482 916 305');
    await tester.enterText(fields.at(3), 'pw1234');
    await tester.pump();
    await tester.tap(find.text('保存'));
    await tester.pumpAndSettle();

    expect(store.managedCount, 1);
    expect(store.devices.single.target, '482916305');
    expect(find.text('办公室'), findsOneWidget);
    expect(find.text('1 台'), findsOneWidget);
  });

  testWidgets('search filters the managed list', (tester) async {
    final store = await pumpPage(tester);
    await store.addDevice(
      name: '办公室',
      target: '1.1.1.1',
      isId: false,
      password: '',
      group: '',
      note: '',
    );
    await tester.pumpAndSettle();

    await tester.enterText(find.byType(TextField).first, 'zzz');
    await tester.pumpAndSettle();

    expect(find.text('办公室'), findsNothing);
    expect(find.text('没有匹配的设备'), findsOneWidget);
  });

  testWidgets('expanded row shows password, history and delete action', (
    tester,
  ) async {
    final store = await pumpPage(tester);
    await store.touch('482916305', 'secret', true);
    await store.addDevice(
      name: '办公室',
      target: '482916305',
      isId: true,
      password: 'secret',
      group: '',
      note: '二楼',
    );
    await tester.pumpAndSettle();

    await tester.tap(find.text('办公室'));
    await tester.pumpAndSettle();
    expect(find.text('保存的密码'), findsOneWidget);
    expect(find.text('连接历史 · 1 次'), findsOneWidget);
    expect(find.text('二楼'), findsOneWidget);

    // The password stays masked until the eye is tapped.
    expect(find.text('secret'), findsNothing);
    await tester.tap(find.byTooltip('显示密码'));
    await tester.pumpAndSettle();
    expect(find.text('secret'), findsOneWidget);

    await tester.ensureVisible(find.text('删除设备'));
    await tester.tap(find.text('删除设备'));
    await tester.pumpAndSettle();
    expect(find.text('删除该设备？'), findsOneWidget);
    await tester.tap(find.text('删除'));
    await tester.pumpAndSettle();

    expect(store.managedCount, 0);
    expect(find.text('还没有添加设备'), findsOneWidget);
  });

  testWidgets('a device card requests a connect with its saved password', (
    tester,
  ) async {
    final store = DeviceStore(cipher: FakeCipher());
    await store.load();
    await store.addDevice(
      name: '办公室',
      target: '482916305',
      isId: true,
      password: 'secret',
      group: '',
      note: '',
    );
    String? connectedTarget;
    String? connectedPassword;
    await tester.pumpWidget(
      MaterialApp(
        home: Scaffold(
          body: SizedBox(
            width: 420,
            height: 800,
            child: DevicesPage(
              store: store,
              onConnect: (target, password) {
                connectedTarget = target;
                connectedPassword = password;
              },
            ),
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();

    await tester.tap(find.text('办公室'));
    await tester.pumpAndSettle();
    await tester.tap(find.text('连接'));
    await tester.pumpAndSettle();

    expect(connectedTarget, '482916305');
    expect(connectedPassword, 'secret');
  });
}
