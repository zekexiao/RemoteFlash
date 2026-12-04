import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'account_client.dart';
import 'device_store.dart';
import 'devices_page.dart';
import 'geist.dart';
import 'native_session.dart';
import 'session_page.dart';
import 'settings_store.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();
  final settings = SettingsStore();
  final devices = DeviceStore();
  await Future.wait([settings.load(), devices.load()]);
  runApp(RemoteflashApp(settings: settings, devices: devices));
}

class RemoteflashApp extends StatelessWidget {
  final SettingsStore settings;
  final DeviceStore devices;
  const RemoteflashApp({
    super.key,
    required this.settings,
    required this.devices,
  });

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'remoteflash',
      debugShowCheckedModeBanner: false,
      theme: buildGeistTheme(),
      home: RootPage(settings: settings, devices: devices),
    );
  }
}

/// Root owns the session lifecycle. While a session is active it takes over
/// the whole screen; otherwise compact widths use bottom navigation and wide
/// layouts use a navigation rail to switch home (connect), devices and
/// settings.
class RootPage extends StatefulWidget {
  final SettingsStore settings;
  final DeviceStore devices;
  const RootPage({super.key, required this.settings, required this.devices});

  @override
  State<RootPage> createState() => _RootPageState();
}

class _RootPageState extends State<RootPage> with WidgetsBindingObserver {
  final _controller = SessionController();
  final _connectRequest = ValueNotifier<DeviceConnectRequest?>(null);
  int _tab = 0;
  bool _inSession = false;

  /// Device record and wall-clock start of the running session, used to fill
  /// the duration of the most recent connection when it ends.
  String? _sessionKey;
  DateTime? _sessionStartedAt;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _controller.onAccountRevoked = () =>
        _handleAccountRevoked('账号已停用或设备已删除，远控会话已结束');
    widget.settings.addListener(_onSettingsChanged);
  }

  @override
  void dispose() {
    _controller.onAccountRevoked = null;
    _connectRequest.dispose();
    widget.settings.removeListener(_onSettingsChanged);
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  void _onSettingsChanged() {
    // Logging out or switching accounts must not leave the previous account's
    // session running with a token that is no longer shown in the UI.
    if (!_inSession || !_controller.accountSession) return;
    if (widget.settings.accountToken != _controller.accountTokenUsed) {
      _handleAccountRevoked('账号已退出或切换，远控会话已结束');
    }
  }

  void _handleAccountRevoked(String message) {
    if (!mounted || !_inSession) return;
    _closeSession();
    ScaffoldMessenger.of(
      context,
    ).showSnackBar(SnackBar(content: Text(message)));
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (!_inSession) return;
    switch (state) {
      case AppLifecycleState.paused:
      case AppLifecycleState.hidden:
        _controller.setBackground(true);
      case AppLifecycleState.resumed:
        _controller.setBackground(false);
      default:
        break;
    }
  }

  void _openSession(String deviceKey) {
    _sessionKey = deviceKey;
    _sessionStartedAt = DateTime.now();
    setState(() => _inSession = true);
  }

  void _closeSession() {
    _controller.stop();
    final key = _sessionKey;
    final started = _sessionStartedAt;
    _sessionKey = null;
    _sessionStartedAt = null;
    if (key != null && started != null) {
      final secs = DateTime.now().difference(started).inSeconds;
      widget.devices.recordDuration(key, secs);
    }
    setState(() => _inSession = false);
  }

  /// Devices page connect action: hand the intent to the home tab, which owns
  /// the form, relay validation and ticket lookup.
  void _connectToDevice(String target, String password) {
    setState(() => _tab = 0);
    _connectRequest.value = DeviceConnectRequest(target, password);
  }

  Widget _tabStack() {
    return IndexedStack(
      index: _tab,
      children: [
        HomeTab(
          controller: _controller,
          settings: widget.settings,
          devices: widget.devices,
          connectRequest: _connectRequest,
          onConnected: _openSession,
        ),
        DevicesPage(store: widget.devices, onConnect: _connectToDevice),
        SettingsTab(settings: widget.settings),
      ],
    );
  }

  Widget _navigationRail() {
    return Container(
      width: 88,
      decoration: const BoxDecoration(
        color: Colors.white,
        border: Border(right: BorderSide(color: GeistColors.line)),
      ),
      child: NavigationRail(
        backgroundColor: Colors.white,
        selectedIndex: _tab,
        onDestinationSelected: (i) => setState(() => _tab = i),
        labelType: NavigationRailLabelType.all,
        useIndicator: false,
        minWidth: 88,
        groupAlignment: -1,
        selectedIconTheme: const IconThemeData(
          color: GeistColors.ink,
          size: 20,
        ),
        unselectedIconTheme: const IconThemeData(
          color: GeistColors.inkSecondary,
          size: 20,
        ),
        selectedLabelTextStyle: const TextStyle(
          color: GeistColors.ink,
          fontSize: 11,
          fontWeight: FontWeight.w600,
        ),
        unselectedLabelTextStyle: const TextStyle(
          color: GeistColors.inkSecondary,
          fontSize: 11,
        ),
        destinations: const [
          NavigationRailDestination(
            icon: Icon(Icons.home_outlined),
            label: Text('主页'),
          ),
          NavigationRailDestination(
            icon: Icon(Icons.devices_outlined),
            label: Text('设备'),
          ),
          NavigationRailDestination(
            icon: Icon(Icons.settings_outlined),
            label: Text('设置'),
          ),
        ],
      ),
    );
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
    final useRail = MediaQuery.sizeOf(context).width >= 600;
    return AnnotatedRegion<SystemUiOverlayStyle>(
      value: const SystemUiOverlayStyle(
        statusBarColor: Colors.transparent,
        statusBarIconBrightness: Brightness.dark,
        systemNavigationBarColor: Colors.white,
        systemNavigationBarIconBrightness: Brightness.dark,
      ),
      child: Scaffold(
        body: SafeArea(
          child: useRail
              ? Row(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    _navigationRail(),
                    Expanded(child: _tabStack()),
                  ],
                )
              : _tabStack(),
        ),
        bottomNavigationBar: useRail
            ? null
            : GeistBottomNavigationBar(
                selectedIndex: _tab,
                onSelected: (i) => setState(() => _tab = i),
                destinations: const [
                  GeistDestination(icon: Icons.home_outlined, label: '主页'),
                  GeistDestination(icon: Icons.devices_outlined, label: '设备'),
                  GeistDestination(icon: Icons.settings_outlined, label: '设置'),
                ],
              ),
      ),
    );
  }
}

class HomeTab extends StatefulWidget {
  final SessionController controller;
  final SettingsStore settings;
  final DeviceStore devices;
  final ValueNotifier<DeviceConnectRequest?> connectRequest;
  final void Function(String deviceKey) onConnected;
  const HomeTab({
    super.key,
    required this.controller,
    required this.settings,
    required this.devices,
    required this.connectRequest,
    required this.onConnected,
  });

  @override
  State<HomeTab> createState() => _HomeTabState();
}

class _HomeTabState extends State<HomeTab> {
  final _target = TextEditingController();
  final _password = TextEditingController();
  final _passwordFocus = FocusNode();
  bool _connecting = false;
  String? _error;

  bool get _canConnect =>
      _target.text.trim().isNotEmpty &&
      _password.text.length >= 4 &&
      !_connecting;

  @override
  void initState() {
    super.initState();
    widget.connectRequest.addListener(_onConnectRequest);
    _onConnectRequest();
  }

  @override
  void didUpdateWidget(covariant HomeTab oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.connectRequest != widget.connectRequest) {
      oldWidget.connectRequest.removeListener(_onConnectRequest);
      widget.connectRequest.addListener(_onConnectRequest);
    }
  }

  @override
  void dispose() {
    widget.connectRequest.removeListener(_onConnectRequest);
    _target.dispose();
    _password.dispose();
    _passwordFocus.dispose();
    super.dispose();
  }

  /// A device card's connect action arrives here; fill the form and connect
  /// immediately when the saved password is usable, otherwise leave the
  /// cursor in the password field.
  void _onConnectRequest() {
    final req = widget.connectRequest.value;
    if (req == null) return;
    widget.connectRequest.value = null;
    _target.text = req.target;
    _password.text = req.password;
    setState(() => _error = null);
    if (_canConnect) {
      _connect();
    } else {
      // The home tab may still be offstage during this frame (the caller
      // switched tabs just before notifying), so wait for it to be visible
      // before asking for the keyboard.
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted) _passwordFocus.requestFocus();
      });
    }
  }

  Future<void> _connect() async {
    setState(() {
      _connecting = true;
      _error = null;
    });
    // 9-digit input is a device id registered at the relay; anything else is
    // a host address for the direct path. IDs are stored compact so the same
    // machine keys one device record however it was typed.
    final rawTarget = _target.text.trim();
    final isId = DeviceStore.isDeviceId(rawTarget);
    final target = DeviceStore.normalizeTarget(rawTarget);
    if (isId) _target.text = target;
    final s = widget.settings;
    if (isId && s.relayServer.isEmpty) {
      setState(() {
        _connecting = false;
        _error = '通过设备 ID 连接需要先在设置中配置中继服务器。';
      });
      return;
    }
    Uint8List? accountTicket;
    var accountTicketTtl = 0;
    if (isId && s.accountServer.isNotEmpty && s.accountToken.isNotEmpty) {
      try {
        final ticket = await AccountApi.ticket(
          s.accountServer,
          s.accountToken,
          target,
        );
        accountTicket = ticket.bytes;
        accountTicketTtl = ticket.ttlSecs;
      } on AccountException catch (e) {
        if (!mounted) return;
        setState(() {
          _connecting = false;
          _error = '账号票据：${e.message}';
        });
        return;
      }
    }
    final ok = await widget.controller.start(
      isId ? '' : target,
      s.hostPort,
      _password.text,
      s.relayServer,
      s.relayKey,
      accountTicket,
      isId ? target : '',
      s.forceRelay,
      accountServer: s.accountServer,
      accountToken: s.accountToken,
      accountTicketTtlSecs: accountTicketTtl,
    );
    if (!mounted) return;
    if (!ok) {
      setState(() {
        _connecting = false;
        _error = '连接失败：无法建立会话';
      });
      return;
    }
    final up = await widget.controller.waitConnected(
      const Duration(seconds: 15),
      // Direct (IP) first contact: the host is authenticated only by the
      // fingerprint the user compares out of band. Nothing opens until this
      // dialog accepts.
      hostKeyPrompt: (target, fingerprint) async {
        if (!mounted) return false;
        final accepted = await showDialog<bool>(
          context: context,
          barrierDismissible: false,
          builder: (ctx) => AlertDialog(
            title: const Text('首次连接到这台主机'),
            content: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text('请在主机控制中心的「共享本机」卡片里核对指纹，不一致时不要连接。\n$target'),
                const SizedBox(height: 12),
                SelectableText(
                  fingerprint,
                  style: const TextStyle(fontFamily: 'monospace', fontSize: 13),
                ),
              ],
            ),
            actions: [
              TextButton(
                onPressed: () => Navigator.of(ctx).pop(false),
                child: const Text('取消'),
              ),
              FilledButton(
                onPressed: () => Navigator.of(ctx).pop(true),
                child: const Text('信任并连接'),
              ),
            ],
          ),
        );
        return accepted == true;
      },
    );
    if (!mounted) return;
    setState(() => _connecting = false);
    if (up) {
      await widget.devices.touch(target, _password.text, isId);
      widget.onConnected(DeviceStore.makeKey(target, isId));
    } else {
      final reason = widget.controller.stats.failReason;
      await widget.controller.stop();
      if (!mounted) return;
      setState(() => _error = '连接失败：${sessionFailMessage(reason)}');
    }
  }

  void _fillFromRecent(DeviceRecord r) {
    setState(() {
      _target.text = r.target;
      _password.text = r.password;
      _error = null;
    });
  }

  void _quickConnect(DeviceRecord r) {
    _fillFromRecent(r);
    if (_canConnect) {
      _connect();
    } else {
      _passwordFocus.requestFocus();
    }
  }

  List<Widget> _connectFormChildren() {
    return [
      const Text(
        '远程控制',
        style: TextStyle(
          color: GeistColors.ink,
          fontSize: 14,
          fontWeight: FontWeight.w600,
        ),
      ),
      const SizedBox(height: 16),
      const GeistFieldLabel('设备 ID 或 IP 地址'),
      GeistTextField(
        controller: _target,
        hint: '482 916 305 或 192.168.1.23',
        monospace: true,
        onChanged: (_) => setState(() {}),
      ),
      const SizedBox(height: 12),
      const GeistFieldLabel('密码'),
      GeistTextField(
        controller: _password,
        focusNode: _passwordFocus,
        hint: '临时或长期密码',
        obscureText: true,
        monospace: true,
        onChanged: (_) => setState(() {}),
        onSubmitted: (_) {
          if (_canConnect) _connect();
        },
      ),
      const SizedBox(height: 16),
      GeistPrimaryButton(
        text: _connecting ? '连接中…' : '连接',
        onPressed: _canConnect ? _connect : null,
      ),
      if (_error != null)
        Padding(
          padding: const EdgeInsets.only(top: 10),
          child: Text(
            _error!,
            style: const TextStyle(color: GeistColors.danger, fontSize: 12),
          ),
        ),
    ];
  }

  List<Widget> _recentRows(List<DeviceRecord> recents) {
    return [
      for (final r in recents)
        _RecentConnectionRow(
          recent: r,
          time: r.time,
          connecting: _connecting,
          onTap: () => _fillFromRecent(r),
          onQuickConnect: () => _quickConnect(r),
          onManage: r.managed
              ? null
              : () => widget.devices.manage(r.target, r.isId),
          onRemove: r.managed
              ? null
              : () => widget.devices.removeDevice(r.key),
        ),
    ];
  }

  Widget _connectCard(
    List<DeviceRecord> recents, {
    required bool includeRecents,
  }) {
    return GeistCard(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          ..._connectFormChildren(),
          if (includeRecents && recents.isNotEmpty) ...[
            Container(
              height: 1,
              margin: const EdgeInsets.only(top: 18),
              color: GeistColors.line,
            ),
            const Padding(
              padding: EdgeInsets.only(top: 10, bottom: 4),
              child: Text(
                '最近连接',
                style: TextStyle(color: GeistColors.inkTertiary, fontSize: 11),
              ),
            ),
            ..._recentRows(recents),
          ],
        ],
      ),
    );
  }

  Widget _recentsCard(List<DeviceRecord> recents) {
    return GeistCard(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          const Text(
            '最近连接',
            style: TextStyle(
              color: GeistColors.ink,
              fontSize: 14,
              fontWeight: FontWeight.w600,
            ),
          ),
          const SizedBox(height: 10),
          if (recents.isEmpty)
            const Padding(
              padding: EdgeInsets.symmetric(vertical: 18),
              child: Center(
                child: Text(
                  '暂无最近连接',
                  style: TextStyle(
                    color: GeistColors.inkTertiary,
                    fontSize: 12,
                  ),
                ),
              ),
            )
          else
            ..._recentRows(recents),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    return AnimatedBuilder(
      animation: Listenable.merge([widget.settings, widget.devices]),
      builder: (context, _) {
        final recents = widget.devices.devices;
        return LayoutBuilder(
          builder: (context, constraints) {
            final twoPane = constraints.maxWidth >= 760;
            return Align(
              alignment: Alignment.topCenter,
              child: ConstrainedBox(
                constraints: BoxConstraints(maxWidth: twoPane ? 1100 : 560),
                child: ListView(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 18,
                  ),
                  children: [
                    const Row(
                      children: [
                        Text(
                          'remoteflash',
                          style: TextStyle(
                            color: GeistColors.ink,
                            fontSize: 17,
                            fontWeight: FontWeight.w600,
                            letterSpacing: -0.2,
                          ),
                        ),
                        Spacer(),
                        Text(
                          '控制端',
                          style: TextStyle(
                            color: GeistColors.inkTertiary,
                            fontSize: 11,
                          ),
                        ),
                      ],
                    ),
                    const SizedBox(height: 18),
                    if (twoPane)
                      Row(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          Expanded(
                            flex: 5,
                            child: _connectCard(recents, includeRecents: false),
                          ),
                          const SizedBox(width: 16),
                          Expanded(flex: 4, child: _recentsCard(recents)),
                        ],
                      )
                    else
                      _connectCard(recents, includeRecents: true),
                  ],
                ),
              ),
            );
          },
        );
      },
    );
  }
}

class _RecentConnectionRow extends StatelessWidget {
  final DeviceRecord recent;
  final String time;
  final bool connecting;
  final VoidCallback onTap;
  final VoidCallback onQuickConnect;

  /// Null for managed devices: promotion and deletion happen on the devices
  /// page so the two lists never disagree.
  final VoidCallback? onManage;
  final VoidCallback? onRemove;

  const _RecentConnectionRow({
    required this.recent,
    required this.time,
    required this.connecting,
    required this.onTap,
    required this.onQuickConnect,
    required this.onManage,
    required this.onRemove,
  });

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 2),
      child: Material(
        color: Colors.transparent,
        borderRadius: BorderRadius.circular(6),
        child: InkWell(
          borderRadius: BorderRadius.circular(6),
          onTap: onTap,
          child: SizedBox(
            height: 46,
            child: Row(
              children: [
                const SizedBox(width: 8),
                Expanded(
                  child: Column(
                    mainAxisAlignment: MainAxisAlignment.center,
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(
                        recent.target,
                        overflow: TextOverflow.ellipsis,
                        style: const TextStyle(
                          color: GeistColors.inkSecondary,
                          fontSize: 13,
                          fontFamily: 'monospace',
                        ),
                      ),
                      if (time.isNotEmpty)
                        Text(
                          time,
                          style: const TextStyle(
                            color: GeistColors.inkTertiary,
                            fontSize: 11,
                          ),
                        ),
                    ],
                  ),
                ),
                if (recent.managed)
                  const Tooltip(
                    message: '已在设备中',
                    child: Icon(
                      Icons.check_circle_outline,
                      size: 16,
                      color: GeistColors.inkTertiary,
                    ),
                  )
                else
                  GeistIconButton(
                    icon: Icons.playlist_add,
                    tooltip: '添加到设备',
                    onPressed: onManage,
                  ),
                GeistIconButton(
                  icon: Icons.bolt,
                  tooltip: '直接连接',
                  color: GeistColors.accent,
                  onPressed: connecting ? null : onQuickConnect,
                ),
                if (onRemove != null)
                  GeistIconButton(
                    icon: Icons.close,
                    tooltip: '删除记录',
                    onPressed: onRemove,
                  ),
                const SizedBox(width: 4),
              ],
            ),
          ),
        ),
      ),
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
  late final TextEditingController _relayKey;
  late final TextEditingController _port;
  late final TextEditingController _accountServer;
  late final TextEditingController _accountEmail;
  late final TextEditingController _accountPassword;
  bool _accountBusy = false;
  String _accountStatus = '';
  List<Map<String, dynamic>> _accountDevices = const [];

  @override
  void initState() {
    super.initState();
    _relay = TextEditingController(text: widget.settings.relayServer);
    _relayKey = TextEditingController(text: widget.settings.relayKey);
    _port = TextEditingController(text: widget.settings.hostPort.toString());
    _accountServer = TextEditingController(text: widget.settings.accountServer);
    _accountEmail = TextEditingController(text: widget.settings.accountEmail);
    _accountPassword = TextEditingController();
  }

  @override
  void dispose() {
    _relay.dispose();
    _relayKey.dispose();
    _port.dispose();
    _accountServer.dispose();
    _accountEmail.dispose();
    _accountPassword.dispose();
    super.dispose();
  }

  Future<void> _login() async {
    setState(() {
      _accountBusy = true;
      _accountStatus = '正在登录...';
    });
    try {
      final result = await AccountApi.login(
        _accountServer.text,
        _accountEmail.text,
        _accountPassword.text,
      );
      await widget.settings.setAccountLogin(
        _accountServer.text,
        result.email,
        result.token,
        result.plan,
      );
      _accountPassword.clear();
      await _refreshDevices();
      if (!mounted) return;
      setState(() => _accountStatus = '已登录（${result.plan}）');
    } on AccountException catch (e) {
      if (!mounted) return;
      setState(() => _accountStatus = e.message);
    } finally {
      if (mounted) setState(() => _accountBusy = false);
    }
  }

  Future<void> _refreshDevices() async {
    final s = widget.settings;
    if (s.accountToken.isEmpty) return;
    try {
      final list = await AccountApi.devices(s.accountServer, s.accountToken);
      if (!mounted) return;
      setState(() {
        _accountDevices = list;
        _accountStatus = '设备列表已更新';
      });
    } on AccountException catch (e) {
      if (!mounted) return;
      setState(() => _accountStatus = e.message);
    }
  }

  Future<void> _logout() async {
    await widget.settings.clearAccount();
    if (!mounted) return;
    setState(() {
      _accountDevices = const [];
      _accountStatus = '已退出登录';
    });
  }

  @override
  Widget build(BuildContext context) {
    final s = widget.settings;
    final contentMaxWidth = MediaQuery.sizeOf(context).width >= 700
        ? 720.0
        : 560.0;
    return AnimatedBuilder(
      animation: s,
      builder: (context, _) {
        return Align(
          alignment: Alignment.topCenter,
          child: ConstrainedBox(
            constraints: BoxConstraints(maxWidth: contentMaxWidth),
            child: ListView(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 18),
              children: [
                const Text(
                  '设置',
                  style: TextStyle(
                    color: GeistColors.ink,
                    fontSize: 16,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                const SizedBox(height: 16),
                GeistCard(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      const GeistSectionHeader('连接', subtitle: '本机作为控制端连接其他设备'),
                      const SizedBox(height: 16),
                      const GeistFieldLabel('中继服务器地址'),
                      GeistTextField(
                        controller: _relay,
                        hint: 'host:port，留空表示未配置',
                        monospace: true,
                        onChanged: (v) => s.setRelayServer(v),
                      ),
                      const SizedBox(height: 14),
                      const GeistFieldLabel('中继访问密钥'),
                      GeistTextField(
                        controller: _relayKey,
                        hint: '中继启用访问密钥时填写',
                        monospace: true,
                        obscureText: true,
                        onChanged: (v) => s.setRelayKey(v),
                      ),
                      const SizedBox(height: 14),
                      Row(
                        children: [
                          const Expanded(
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Text(
                                  '强制走中继',
                                  style: TextStyle(
                                    color: GeistColors.ink,
                                    fontSize: 13,
                                  ),
                                ),
                                SizedBox(height: 2),
                                Text(
                                  '跳过直连打洞，全部流量经中继转发',
                                  style: TextStyle(
                                    color: GeistColors.inkTertiary,
                                    fontSize: 11,
                                  ),
                                ),
                              ],
                            ),
                          ),
                          Switch(
                            value: s.forceRelay,
                            activeThumbColor: Colors.white,
                            activeTrackColor: GeistColors.ink,
                            onChanged: (v) => s.setForceRelay(v),
                          ),
                        ],
                      ),
                      const SizedBox(height: 12),
                      const GeistFieldLabel('主机端口'),
                      SizedBox(
                        width: 130,
                        child: GeistTextField(
                          controller: _port,
                          keyboardType: TextInputType.number,
                          monospace: true,
                          onChanged: (v) {
                            final p = int.tryParse(v.trim());
                            if (p != null && p > 0 && p < 65536) {
                              s.setHostPort(p);
                            }
                          },
                        ),
                      ),
                    ],
                  ),
                ),
                const SizedBox(height: 16),
                GeistCard(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      const GeistSectionHeader(
                        '账号（可选）',
                        subtitle: '登录后由账号服务器签发设备证书和会话票据',
                      ),
                      const SizedBox(height: 16),
                      const GeistFieldLabel('账号服务器'),
                      GeistTextField(
                        controller: _accountServer,
                        hint: 'https://account.example.com',
                        monospace: true,
                        onChanged: (v) => s.setAccountServer(v),
                      ),
                      const SizedBox(height: 14),
                      const GeistFieldLabel('邮箱'),
                      GeistTextField(
                        controller: _accountEmail,
                        hint: 'you@example.com',
                        onChanged: (v) => s.setAccountEmail(v),
                      ),
                      const SizedBox(height: 14),
                      const GeistFieldLabel('密码'),
                      GeistTextField(
                        controller: _accountPassword,
                        obscureText: true,
                        onSubmitted: (_) => _accountBusy ? null : _login(),
                      ),
                      const SizedBox(height: 14),
                      GeistPrimaryButton(
                        text: _accountBusy
                            ? '请稍候...'
                            : (s.accountToken.isEmpty ? '登录' : '重新登录'),
                        onPressed: _accountBusy ? null : _login,
                      ),
                      if (s.accountToken.isNotEmpty) ...[
                        const SizedBox(height: 8),
                        Row(
                          children: [
                            Expanded(
                              child: Text(
                                '已登录 ${s.accountEmail} · ${s.accountPlan.isEmpty ? "free" : s.accountPlan}',
                                style: const TextStyle(
                                  color: GeistColors.inkTertiary,
                                  fontSize: 11,
                                ),
                              ),
                            ),
                            TextButton(
                              onPressed: _logout,
                              child: const Text('退出'),
                            ),
                          ],
                        ),
                        const SizedBox(height: 8),
                        Row(
                          children: [
                            TextButton(
                              onPressed: _refreshDevices,
                              child: const Text('刷新设备'),
                            ),
                          ],
                        ),
                        for (final device in _accountDevices)
                          Padding(
                            padding: const EdgeInsets.only(top: 4),
                            child: Text(
                              '${device["device_id"]}  ${device["name"] ?? ""}',
                              style: const TextStyle(
                                color: GeistColors.ink,
                                fontSize: 12,
                                fontFamily: 'monospace',
                              ),
                            ),
                          ),
                      ],
                      if (_accountStatus.isNotEmpty) ...[
                        const SizedBox(height: 8),
                        Text(
                          _accountStatus,
                          style: const TextStyle(
                            color: GeistColors.inkTertiary,
                            fontSize: 11,
                          ),
                        ),
                      ],
                    ],
                  ),
                ),
                const SizedBox(height: 16),
                GeistCard(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      const GeistSectionHeader('画质', subtitle: '新会话开始时应用'),
                      const SizedBox(height: 16),
                      GeistSegmentedControl<int>(
                        segments: const [
                          GeistSegment(0, '省流'),
                          GeistSegment(1, '均衡'),
                          GeistSegment(2, '原画'),
                        ],
                        selected: s.defaultQuality,
                        onChanged: (v) => s.setDefaultQuality(v),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
        );
      },
    );
  }
}
