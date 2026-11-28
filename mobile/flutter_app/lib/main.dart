import 'package:flutter/material.dart';
import 'native_session.dart';
import 'session_page.dart';
import 'settings_store.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();
  final settings = SettingsStore();
  await settings.load();
  runApp(RemoteflashApp(settings: settings));
}

class RemoteflashApp extends StatelessWidget {
  final SettingsStore settings;
  const RemoteflashApp({super.key, required this.settings});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'remoteflash',
      theme: ThemeData.dark(useMaterial3: true),
      home: RootPage(settings: settings),
    );
  }
}

/// Root owns the session lifecycle. While a session is active it takes over
/// the whole screen; otherwise the bottom navigation switches between the
/// home (connect) tab and the settings tab.
class RootPage extends StatefulWidget {
  final SettingsStore settings;
  const RootPage({super.key, required this.settings});

  @override
  State<RootPage> createState() => _RootPageState();
}

class _RootPageState extends State<RootPage> {
  final _controller = SessionController();
  int _tab = 0;
  bool _inSession = false;

  void _openSession() => setState(() => _inSession = true);

  void _closeSession() {
    _controller.stop();
    setState(() => _inSession = false);
  }

  @override
  Widget build(BuildContext context) {
    if (_inSession) {
      return SessionPage(
        controller: _controller,
        onDisconnect: _closeSession,
        initialQuality: widget.settings.defaultQuality,
      );
    }
    return Scaffold(
      body: SafeArea(
        child: IndexedStack(
          index: _tab,
          children: [
            HomeTab(
              controller: _controller,
              settings: widget.settings,
              onConnected: _openSession,
            ),
            SettingsTab(settings: widget.settings),
          ],
        ),
      ),
      bottomNavigationBar: NavigationBar(
        selectedIndex: _tab,
        onDestinationSelected: (i) => setState(() => _tab = i),
        destinations: const [
          NavigationDestination(icon: Icon(Icons.home_outlined), selectedIcon: Icon(Icons.home), label: '主页'),
          NavigationDestination(icon: Icon(Icons.settings_outlined), selectedIcon: Icon(Icons.settings), label: '设置'),
        ],
      ),
    );
  }
}

class HomeTab extends StatefulWidget {
  final SessionController controller;
  final SettingsStore settings;
  final VoidCallback onConnected;
  const HomeTab({super.key, required this.controller, required this.settings, required this.onConnected});

  @override
  State<HomeTab> createState() => _HomeTabState();
}

class _HomeTabState extends State<HomeTab> {
  final _target = TextEditingController();
  final _password = TextEditingController();
  bool _connecting = false;
  String? _error;

  bool get _canConnect => _target.text.trim().isNotEmpty && _password.text.length >= 4 && !_connecting;

  Future<void> _connect() async {
    setState(() {
      _connecting = true;
      _error = null;
    });
    // 9-digit input is a device id registered at the relay; anything else is
    // a host address for the direct path.
    final target = _target.text.trim();
    final isId = RegExp(r'^\d{9}$').hasMatch(target);
    final s = widget.settings;
    final ok = await widget.controller.start(
      isId ? '' : target,
      s.hostPort,
      _password.text,
      s.relayServer,
      isId ? target : '',
      s.forceRelay,
    );
    if (!mounted) return;
    setState(() => _connecting = false);
    if (ok) {
      s.recordConnection(target, _password.text);
      widget.onConnected();
    } else {
      setState(() => _error = '连接失败：无法建立会话');
    }
  }

  void _fillFromRecent(RecentConnection r) {
    setState(() {
      _target.text = r.target;
      _password.text = r.password;
      _error = null;
    });
  }

  String _fmtTime(int ms) {
    if (ms == 0) return '';
    final t = DateTime.fromMillisecondsSinceEpoch(ms);
    final now = DateTime.now();
    final today = DateTime(now.year, now.month, now.day);
    final day = DateTime(t.year, t.month, t.day);
    final hm = '${t.hour.toString().padLeft(2, '0')}:${t.minute.toString().padLeft(2, '0')}';
    if (day == today) return '今天 $hm';
    if (today.difference(day).inDays == 1) return '昨天 $hm';
    return '${t.month}/${t.day} $hm';
  }

  @override
  Widget build(BuildContext context) {
    return AnimatedBuilder(
      animation: widget.settings,
      builder: (context, _) {
        final recents = widget.settings.recents;
        return ListView(
          padding: const EdgeInsets.all(20),
          children: [
            Text('remoteflash', style: Theme.of(context).textTheme.headlineMedium),
            const SizedBox(height: 20),
            TextField(
              controller: _target,
              decoration: const InputDecoration(
                labelText: '设备 ID 或主机地址',
                border: OutlineInputBorder(),
                prefixIcon: Icon(Icons.computer),
              ),
              onChanged: (_) => setState(() {}),
            ),
            const SizedBox(height: 14),
            TextField(
              controller: _password,
              obscureText: true,
              decoration: const InputDecoration(
                labelText: '密码',
                border: OutlineInputBorder(),
                prefixIcon: Icon(Icons.key),
              ),
              onChanged: (_) => setState(() {}),
              onSubmitted: (_) {
                if (_canConnect) _connect();
              },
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
            if (recents.isNotEmpty) ...[
              const SizedBox(height: 28),
              Text('最近连接', style: Theme.of(context).textTheme.titleMedium),
              const SizedBox(height: 8),
              for (final r in recents)
                Card(
                  margin: const EdgeInsets.only(bottom: 8),
                  clipBehavior: Clip.antiAlias,
                  child: ListTile(
                    leading: const Icon(Icons.history),
                    title: Text(r.target),
                    subtitle: Text(_fmtTime(r.lastAtMs)),
                    trailing: Row(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        IconButton(
                          icon: const Icon(Icons.bolt, color: Colors.amber),
                          tooltip: '直接连接',
                          onPressed: _connecting
                              ? null
                              : () {
                                  _fillFromRecent(r);
                                  _connect();
                                },
                        ),
                        IconButton(
                          icon: const Icon(Icons.close, size: 20),
                          tooltip: '删除',
                          onPressed: () => widget.settings.removeRecent(r.target),
                        ),
                      ],
                    ),
                    onTap: () => _fillFromRecent(r),
                  ),
                ),
            ],
          ],
        );
      },
    );
  }
}

class SettingsTab extends StatefulWidget {
  final SettingsStore settings;
  const SettingsTab({super.key, required this.settings});

  @override
  State<SettingsTab> createState() => _SettingsTabState();
}

class _SettingsTabState extends State<SettingsTab> {
  late final TextEditingController _relay;
  late final TextEditingController _port;

  @override
  void initState() {
    super.initState();
    _relay = TextEditingController(text: widget.settings.relayServer);
    _port = TextEditingController(text: widget.settings.hostPort.toString());
  }

  @override
  void dispose() {
    _relay.dispose();
    _port.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final s = widget.settings;
    return AnimatedBuilder(
      animation: s,
      builder: (context, _) {
        return ListView(
          padding: const EdgeInsets.all(20),
          children: [
            Text('设置', style: Theme.of(context).textTheme.headlineMedium),
            const SizedBox(height: 20),
            Text('中继', style: Theme.of(context).textTheme.titleMedium),
            const SizedBox(height: 8),
            TextField(
              controller: _relay,
              decoration: const InputDecoration(
                labelText: '中继服务器地址',
                hintText: 'host:port，留空表示未配置',
                border: OutlineInputBorder(),
                prefixIcon: Icon(Icons.cloud_outlined),
              ),
              onChanged: (v) => s.setRelayServer(v),
            ),
            SwitchListTile(
              title: const Text('强制走中继'),
              subtitle: const Text('跳过直连打洞，全部流量经中继转发'),
              value: s.forceRelay,
              onChanged: (v) => s.setForceRelay(v),
            ),
            const SizedBox(height: 16),
            Text('连接', style: Theme.of(context).textTheme.titleMedium),
            const SizedBox(height: 8),
            TextField(
              controller: _port,
              keyboardType: TextInputType.number,
              decoration: const InputDecoration(
                labelText: '主机端口',
                border: OutlineInputBorder(),
                prefixIcon: Icon(Icons.lan_outlined),
              ),
              onChanged: (v) {
                final p = int.tryParse(v.trim());
                if (p != null && p > 0 && p < 65536) s.setHostPort(p);
              },
            ),
            const SizedBox(height: 16),
            Text('画质', style: Theme.of(context).textTheme.titleMedium),
            const SizedBox(height: 8),
            ListTile(
              title: const Text('默认画质'),
              subtitle: const Text('新会话开始时应用'),
              trailing: SegmentedButton<int>(
                segments: const [
                  ButtonSegment(value: 0, label: Text('省流')),
                  ButtonSegment(value: 1, label: Text('均衡')),
                  ButtonSegment(value: 2, label: Text('原画')),
                ],
                selected: {s.defaultQuality},
                onSelectionChanged: (v) => s.setDefaultQuality(v.first),
              ),
            ),
          ],
        );
      },
    );
  }
}
