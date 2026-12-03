import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/account_client.dart';

void main() {
  test('account requests reject remote HTTP URLs', () async {
    await expectLater(
      AccountApi.devices('http://example.test', 'test-token'),
      throwsA(
        isA<AccountException>().having(
          (error) => error.message,
          'message',
          '账号服务器必须使用 HTTPS',
        ),
      ),
    );
  });

  test('account requests stop at redirects', () async {
    final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    addTearDown(() => server.close(force: true));
    final paths = <String>[];
    server.listen((request) async {
      paths.add(request.uri.path);
      if (request.uri.path == '/v1/devices') {
        request.response.statusCode = HttpStatus.temporaryRedirect;
        request.response.headers.set(HttpHeaders.locationHeader, '/redirected');
      } else {
        request.response.write('{"devices":[]}');
      }
      await request.response.close();
    });

    await expectLater(
      AccountApi.devices('http://127.0.0.1:${server.port}', 'test-token'),
      throwsA(
        isA<AccountException>().having(
          (error) => error.status,
          'status',
          HttpStatus.temporaryRedirect,
        ),
      ),
    );
    expect(paths, ['/v1/devices']);
  });

  test('ticket reports the lifetime the session refreshes against', () async {
    final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    addTearDown(() => server.close(force: true));
    final ticket = base64Encode(List<int>.filled(144, 7));
    server.listen((request) async {
      final now = DateTime.now().millisecondsSinceEpoch ~/ 1000;
      request.response.headers.contentType = ContentType.json;
      request.response.write(
        '{"ticket":"$ticket","expires_at":${now + 90}}',
      );
      await request.response.close();
    });

    final result = await AccountApi.ticket(
      'http://127.0.0.1:${server.port}',
      'test-token',
      '123456789',
    );
    expect(result.bytes.length, 144);
    expect(result.ttlSecs, inInclusiveRange(80, 90));
  });
}
