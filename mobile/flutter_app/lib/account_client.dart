import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

/// Minimal client for the remoteflash account control plane.
class AccountApi {
  static Future<Map<String, dynamic>> _request(
    String server,
    String method,
    String path, {
    Map<String, dynamic>? body,
    String? token,
  }) async {
    final base = server.trim().replaceFirst(RegExp(r'/+$'), '');
    if (base.isEmpty) throw const AccountException('请先填写账号服务器');
    final uri = Uri.tryParse(base);
    final loopback = uri?.host == '127.0.0.1' || uri?.host == '::1';
    if (uri == null ||
        uri.host.isEmpty ||
        uri.authority.contains('@') ||
        uri.hasQuery ||
        uri.hasFragment ||
        (uri.scheme != 'https' && !(loopback && uri.scheme == 'http'))) {
      throw const AccountException('账号服务器必须使用 HTTPS');
    }
    final client = HttpClient()
      ..connectionTimeout = const Duration(seconds: 10);
    try {
      final req = await client.openUrl(method, Uri.parse('$base$path'));
      req.followRedirects = false;
      req.headers.contentType = ContentType.json;
      if (token != null && token.isNotEmpty) {
        req.headers.set(HttpHeaders.authorizationHeader, 'Bearer $token');
      }
      if (body != null) req.write(jsonEncode(body));
      final res = await req.close().timeout(const Duration(seconds: 12));
      if (res.isRedirect) {
        throw AccountException('账号服务器返回了重定向', status: res.statusCode);
      }
      final text = await res.transform(utf8.decoder).join();
      Map<String, dynamic> json = const {};
      if (text.isNotEmpty) {
        final decoded = jsonDecode(text);
        if (decoded is Map<String, dynamic>) json = decoded;
      }
      if (res.statusCode < 200 || res.statusCode >= 300) {
        throw AccountException(
          json['message'] as String? ?? 'HTTP ${res.statusCode}',
          status: res.statusCode,
        );
      }
      return json;
    } on AccountException {
      rethrow;
    } on IOException {
      throw const AccountException('无法连接账号服务器');
    } on TimeoutException {
      throw const AccountException('账号服务器超时');
    } finally {
      client.close(force: true);
    }
  }

  static Future<({String token, String plan, String email})> login(
    String server,
    String email,
    String password,
  ) async {
    final json = await _request(
      server,
      'POST',
      '/v1/login',
      body: {'email': email.trim(), 'password': password},
    );
    final token = json['token'] as String? ?? '';
    final user = json['user'] as Map<String, dynamic>? ?? const {};
    if (token.isEmpty) throw const AccountException('账号服务器没有返回登录凭据');
    return (
      token: token,
      plan: user['plan'] as String? ?? 'free',
      email: user['email'] as String? ?? email.trim(),
    );
  }

  /// Invalidates the session token at the account server, matching the
  /// control center's logout. Best effort: the caller clears local state even
  /// when the request fails, and a missing token is already signed out.
  static Future<void> logout(String server, String token) async {
    if (token.isEmpty) return;
    await _request(server, 'POST', '/v1/logout', body: const {}, token: token);
  }

  static Future<List<Map<String, dynamic>>> devices(
    String server,
    String token,
  ) async {
    final json = await _request(server, 'GET', '/v1/devices', token: token);
    final list = json['devices'] as List<dynamic>? ?? const [];
    return list.whereType<Map<String, dynamic>>().toList();
  }

  /// Fetches a signed session ticket and the remaining lifetime reported by
  /// the server, so a long session can refresh before it expires.
  static Future<({Uint8List bytes, int ttlSecs})> ticket(
    String server,
    String token,
    String deviceId,
  ) async {
    final json = await _request(
      server,
      'POST',
      '/v1/devices/$deviceId/ticket',
      body: const {},
      token: token,
    );
    final b64 = json['ticket'] as String? ?? '';
    if (b64.isEmpty) throw const AccountException('账号服务器没有返回会话票据');
    final expiresAt = (json['expires_at'] as num?)?.toInt() ?? 0;
    final now = DateTime.now().millisecondsSinceEpoch ~/ 1000;
    final ttl = expiresAt > now ? expiresAt - now : 0;
    return (bytes: base64Decode(b64), ttlSecs: ttl);
  }
}

class AccountException implements Exception {
  final String message;
  final int status;
  const AccountException(this.message, {this.status = 0});

  @override
  String toString() => message;
}
