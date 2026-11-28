import 'package:flutter/material.dart';
import 'native_session.dart';
import 'session_page.dart';

void main() {
  runApp(const RemoteflashApp());
}

class RemoteflashApp extends StatelessWidget {
  const RemoteflashApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'remoteflash',
      theme: ThemeData.dark(useMaterial3: true),
      home: const HomePage(),
    );
  }
}

class HomePage extends StatefulWidget {
  const HomePage({super.key});

  @override
  State<HomePage> createState() => _HomePageState();
}

class _HomePageState extends State<HomePage> {
  final _controller = SessionController();
  bool _inSession = false;

  void _openSession() {
    setState(() => _inSession = true);
  }

  void _closeSession() {
    _controller.stop();
    setState(() => _inSession = false);
  }

  @override
  Widget build(BuildContext context) {
    if (_inSession) {
      return SessionPage(controller: _controller, onDisconnect: _closeSession);
    }
    return ConnectPage(controller: _controller, onConnected: _openSession);
  }
}

class ConnectPage extends StatefulWidget {
  final SessionController controller;
  final VoidCallback onConnected;
  const ConnectPage({super.key, required this.controller, required this.onConnected});

  @override
  State<ConnectPage> createState() => _ConnectPageState();
}

class _ConnectPageState extends State<ConnectPage> {
  final _host = TextEditingController();
  final _password = TextEditingController();
  final _relay = TextEditingController();
  bool _forceRelay = false;
  bool _connecting = false;
  String? _error;

  bool get _canConnect => _host.text.trim().isNotEmpty && _password.text.length >= 4 && !_connecting;

  Future<void> _connect() async {
    setState(() {
      _connecting = true;
      _error = null;
    });
    // 9-digit input is a device id registered at the relay; anything else is
    // a host address for the direct path.
    final target = _host.text.trim();
    final isId = RegExp(r'^\d{9}$').hasMatch(target);
    final ok = await widget.controller.start(
      isId ? '' : target,
      47800,
      _password.text,
      _relay.text.trim(),
      isId ? target : '',
      _forceRelay,
    );
    if (!mounted) return;
    setState(() => _connecting = false);
    if (ok) {
      widget.onConnected();
    } else {
      setState(() => _error = '连接失败：无法建立会话');
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: SafeArea(
        child: Center(
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 420),
            child: ListView(
              shrinkWrap: true,
              padding: const EdgeInsets.all(24),
              children: [
                Text('remoteflash', style: Theme.of(context).textTheme.headlineMedium),
                const SizedBox(height: 32),
                TextField(
                  controller: _host,
                  decoration: const InputDecoration(
                    labelText: '设备 ID 或主机地址',
                    border: OutlineInputBorder(),
                  ),
                  onChanged: (_) => setState(() {}),
                ),
                const SizedBox(height: 16),
                TextField(
                  controller: _password,
                  obscureText: true,
                  decoration: const InputDecoration(
                    labelText: '密码',
                    border: OutlineInputBorder(),
                  ),
                  onChanged: (_) => setState(() {}),
                ),
                const SizedBox(height: 16),
                TextField(
                  controller: _relay,
                  decoration: const InputDecoration(
                    labelText: '中继服务器（可选）',
                    border: OutlineInputBorder(),
                  ),
                ),
                Row(
                  children: [
                    Checkbox(
                      value: _forceRelay,
                      onChanged: (v) => setState(() => _forceRelay = v ?? false),
                    ),
                    const Text('强制走中继'),
                  ],
                ),
                const SizedBox(height: 16),
                FilledButton(
                  onPressed: _canConnect ? _connect : null,
                  child: Padding(
                    padding: const EdgeInsets.symmetric(vertical: 12),
                    child: Text(_connecting ? '连接中…' : '连接'),
                  ),
                ),
                if (_error != null)
                  Padding(
                    padding: const EdgeInsets.only(top: 12),
                    child: Text(_error!, style: TextStyle(color: Theme.of(context).colorScheme.error)),
                  ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}
