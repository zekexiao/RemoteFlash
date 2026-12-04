// Devices page: managed devices only, mirroring control/qml/DevicesView.qml.
// A device becomes managed when the user adds it (dialog or the recent row's
// add action); ad-hoc connections stay in the home recent list and never
// appear here as ungrouped entries. Each managed device has an editable name,
// one group, a saved password, a note and its connection timestamps.
//
// The desktop page expands a row on click and shows a hover connect button;
// touch screens have no hover, so the row expands on tap and the detail holds
// the connect/edit/copy/delete actions. Group chips filter the list; custom
// chips open a rename/delete menu on long press.
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'device_store.dart';
import 'geist.dart';

/// A connect intent handed from the devices page to the home tab.
class DeviceConnectRequest {
  final String target;
  final String password;
  const DeviceConnectRequest(this.target, this.password);
}

class DevicesPage extends StatefulWidget {
  final DeviceStore store;
  final void Function(String target, String password) onConnect;

  const DevicesPage({super.key, required this.store, required this.onConnect});

  @override
  State<DevicesPage> createState() => _DevicesPageState();
}

class _DevicesPageState extends State<DevicesPage> {
  static const _ungrouped = '\u0000ungrouped';

  final _search = TextEditingController();
  String _query = '';
  String _activeGroup = '';
  String? _expandedKey;

  @override
  void dispose() {
    _search.dispose();
    super.dispose();
  }

  bool _matchesGroup(String group) {
    if (_activeGroup.isEmpty) return true;
    if (_activeGroup == _ungrouped) {
      return group.isEmpty || !widget.store.groups.contains(group);
    }
    return group == _activeGroup;
  }

  bool _visible(DeviceRecord d) {
    if (!d.managed) return false;
    if (!_matchesGroup(d.group)) return false;
    if (_query.isEmpty) return true;
    return d.name.toLowerCase().contains(_query) ||
        d.target.toLowerCase().contains(_query);
  }

  Future<void> _showDeviceEditor({DeviceRecord? device}) async {
    await showDialog<void>(
      context: context,
      builder: (ctx) => _DeviceEditDialog(store: widget.store, device: device),
    );
  }

  Future<void> _showGroupDialog({String? rename}) async {
    await showDialog<void>(
      context: context,
      builder: (ctx) => _GroupNameDialog(store: widget.store, rename: rename),
    );
  }

  Future<void> _showGroupMenu(String group, Offset position) async {
    final overlay =
        Overlay.of(context).context.findRenderObject() as RenderBox?;
    if (overlay == null) return;
    final action = await showMenu<String>(
      context: context,
      position: RelativeRect.fromRect(
        position & const Size(1, 1),
        Offset.zero & overlay.size,
      ),
      items: const [
        PopupMenuItem(value: 'rename', child: Text('重命名分组')),
        PopupMenuItem(value: 'delete', child: Text('删除分组')),
      ],
    );
    if (!mounted || action == null) return;
    if (action == 'rename') {
      await _showGroupDialog(rename: group);
    } else if (action == 'delete') {
      if (_activeGroup == group) setState(() => _activeGroup = '');
      await widget.store.removeGroup(group);
    }
  }

  Future<void> _confirmDelete(DeviceRecord d) async {
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: Colors.white,
        surfaceTintColor: Colors.transparent,
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(12),
          side: const BorderSide(color: GeistColors.line),
        ),
        title: const Text(
          '删除该设备？',
          style: TextStyle(
            color: GeistColors.ink,
            fontSize: 14,
            fontWeight: FontWeight.w600,
          ),
        ),
        content: Text(
          '${d.displayName}\n${d.target}',
          style: const TextStyle(color: GeistColors.inkSecondary, fontSize: 12),
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.of(ctx).pop(false),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.of(ctx).pop(true),
            child: const Text('删除'),
          ),
        ],
      ),
    );
    if (ok == true) await widget.store.removeDevice(d.key);
  }

  Future<void> _copyTarget(DeviceRecord d) async {
    await Clipboard.setData(ClipboardData(text: d.target));
    if (!mounted) return;
    ScaffoldMessenger.of(context)
        .showSnackBar(const SnackBar(content: Text('已复制设备 ID')));
  }

  Widget _chip({
    required String label,
    int? count,
    required bool active,
    bool ghost = false,
    VoidCallback? onTap,
    void Function(Offset)? onLongPress,
  }) {
    final foreground = active
        ? Colors.white
        : (ghost ? GeistColors.inkTertiary : GeistColors.inkSecondary);
    return GestureDetector(
      onLongPressStart: onLongPress == null
          ? null
          : (d) => onLongPress(d.globalPosition),
      child: Material(
        color: active
            ? GeistColors.ink
            : (ghost ? Colors.transparent : Colors.white),
        borderRadius: BorderRadius.circular(999),
        child: InkWell(
          borderRadius: BorderRadius.circular(999),
          onTap: onTap,
          child: Container(
            height: 32,
            padding: const EdgeInsets.symmetric(horizontal: 12),
            decoration: BoxDecoration(
              borderRadius: BorderRadius.circular(999),
              border: Border.all(
                color: active ? GeistColors.ink : GeistColors.line,
              ),
            ),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Text(label, style: TextStyle(color: foreground, fontSize: 13)),
                if (count != null && count >= 0) ...[
                  const SizedBox(width: 5),
                  Text(
                    '$count',
                    style: TextStyle(
                      color: active
                          ? const Color(0xFFAAAAAA)
                          : GeistColors.inkTertiary,
                      fontSize: 11,
                    ),
                  ),
                ],
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget _emptyState(String title, String hint) {
    return Padding(
      padding: const EdgeInsets.only(top: 40),
      child: Column(
        children: [
          Text(
            title,
            textAlign: TextAlign.center,
            style: const TextStyle(
              color: GeistColors.inkSecondary,
              fontSize: 13,
            ),
          ),
          const SizedBox(height: 4),
          Text(
            hint,
            textAlign: TextAlign.center,
            style: const TextStyle(
              color: GeistColors.inkTertiary,
              fontSize: 11,
            ),
          ),
        ],
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    return AnimatedBuilder(
      animation: widget.store,
      builder: (context, _) {
        final store = widget.store;
        final visible = store.devices.where(_visible).toList();
        final maxWidth = MediaQuery.sizeOf(context).width >= 700
            ? 720.0
            : 560.0;
        return Align(
          alignment: Alignment.topCenter,
          child: ConstrainedBox(
            constraints: BoxConstraints(maxWidth: maxWidth),
            child: ListView(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 18),
              children: [
                Row(
                  children: [
                    const Text(
                      '设备',
                      style: TextStyle(
                        color: GeistColors.ink,
                        fontSize: 16,
                        fontWeight: FontWeight.w600,
                      ),
                    ),
                    const SizedBox(width: 8),
                    Text(
                      '${store.managedCount} 台',
                      style: const TextStyle(
                        color: GeistColors.inkTertiary,
                        fontSize: 12,
                      ),
                    ),
                    const Spacer(),
                    GeistSmallButton(
                      text: '+ 添加设备',
                      primary: true,
                      onPressed: () => _showDeviceEditor(),
                    ),
                  ],
                ),
                const SizedBox(height: 12),
                GeistTextField(
                  controller: _search,
                  hint: '搜索名称或地址',
                  onChanged: (v) =>
                      setState(() => _query = v.trim().toLowerCase()),
                ),
                const SizedBox(height: 10),
                Wrap(
                  spacing: 6,
                  runSpacing: 6,
                  children: [
                    _chip(
                      label: '全部',
                      count: store.managedCount,
                      active: _activeGroup.isEmpty,
                      onTap: () => setState(() => _activeGroup = ''),
                    ),
                    for (final group in store.groups)
                      _chip(
                        label: group,
                        count: store.groupCount(group),
                        active: _activeGroup == group,
                        onTap: () => setState(() => _activeGroup = group),
                        onLongPress: (pos) => _showGroupMenu(group, pos),
                      ),
                    if (store.ungroupedCount > 0 || _activeGroup == _ungrouped)
                      _chip(
                        label: '未分组',
                        count: store.ungroupedCount,
                        active: _activeGroup == _ungrouped,
                        onTap: () => setState(() => _activeGroup = _ungrouped),
                      ),
                    _chip(
                      label: '+ 新分组',
                      ghost: true,
                      active: false,
                      onTap: () => _showGroupDialog(),
                    ),
                  ],
                ),
                if (store.groups.isNotEmpty)
                  const Padding(
                    padding: EdgeInsets.only(top: 6),
                    child: Text(
                      '长按分组可重命名或删除',
                      style: TextStyle(
                        color: GeistColors.inkTertiary,
                        fontSize: 10,
                      ),
                    ),
                  ),
                const SizedBox(height: 12),
                if (visible.isEmpty)
                  store.managedCount == 0
                      ? _emptyState('还没有添加设备', '在主页的「最近连接」里点「添加」，或用右上角的「添加设备」')
                      : _emptyState('没有匹配的设备', '换个关键词或分组试试')
                else
                  Container(
                    decoration: BoxDecoration(
                      color: Colors.white,
                      borderRadius: BorderRadius.circular(10),
                      border: Border.all(color: GeistColors.line),
                    ),
                    clipBehavior: Clip.antiAlias,
                    child: Column(
                      children: [
                        for (var i = 0; i < visible.length; i++) ...[
                          _DeviceTile(
                            device: visible[i],
                            expanded: _expandedKey == visible[i].key,
                            onToggle: () => setState(() {
                              _expandedKey = _expandedKey == visible[i].key
                                  ? null
                                  : visible[i].key;
                            }),
                            onConnectRequested: () => widget.onConnect(
                              visible[i].target,
                              visible[i].password,
                            ),
                            onEditRequested: () =>
                                _showDeviceEditor(device: visible[i]),
                            onDeleteRequested: () => _confirmDelete(visible[i]),
                            onCopyRequested: () => _copyTarget(visible[i]),
                          ),
                          if (i != visible.length - 1)
                            const Divider(
                              height: 1,
                              thickness: 1,
                              indent: 16,
                              endIndent: 16,
                              color: GeistColors.line,
                            ),
                        ],
                      ],
                    ),
                  ),
                const SizedBox(height: 24),
              ],
            ),
          ),
        );
      },
    );
  }
}

class _DeviceTile extends StatefulWidget {
  final DeviceRecord device;
  final bool expanded;
  final VoidCallback onToggle;
  final VoidCallback onConnectRequested;
  final VoidCallback onEditRequested;
  final VoidCallback onDeleteRequested;
  final VoidCallback onCopyRequested;

  const _DeviceTile({
    required this.device,
    required this.expanded,
    required this.onToggle,
    required this.onConnectRequested,
    required this.onEditRequested,
    required this.onDeleteRequested,
    required this.onCopyRequested,
  });

  @override
  State<_DeviceTile> createState() => _DeviceTileState();
}

class _DeviceTileState extends State<_DeviceTile> {
  bool _pwHidden = true;

  @override
  Widget build(BuildContext context) {
    final d = widget.device;
    return Column(
      children: [
        InkWell(
          onTap: widget.onToggle,
          child: Padding(
            padding: const EdgeInsets.fromLTRB(14, 12, 10, 12),
            child: Row(
              children: [
                Container(
                  width: 34,
                  height: 34,
                  decoration: BoxDecoration(
                    color: const Color(0xFFF5F5F5),
                    borderRadius: BorderRadius.circular(8),
                    border: Border.all(color: GeistColors.line),
                  ),
                  child: const Icon(
                    Icons.desktop_windows_outlined,
                    size: 17,
                    color: GeistColors.inkSecondary,
                  ),
                ),
                const SizedBox(width: 12),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Row(
                        children: [
                          Flexible(
                            child: Text(
                              d.displayName,
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: const TextStyle(
                                color: GeistColors.ink,
                                fontSize: 13,
                                fontWeight: FontWeight.w500,
                              ),
                            ),
                          ),
                          if (d.group.isNotEmpty) ...[
                            const SizedBox(width: 7),
                            Flexible(
                              child: Container(
                                padding: const EdgeInsets.symmetric(
                                  horizontal: 8,
                                  vertical: 2,
                                ),
                                decoration: BoxDecoration(
                                  color: const Color(0xFFF0F6FF),
                                  borderRadius: BorderRadius.circular(999),
                                ),
                                child: Text(
                                  d.group,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: const TextStyle(
                                    color: GeistColors.accent,
                                    fontSize: 11,
                                  ),
                                ),
                              ),
                            ),
                          ],
                        ],
                      ),
                      const SizedBox(height: 2),
                      Row(
                        children: [
                          Expanded(
                            child: Text(
                              d.target,
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: const TextStyle(
                                color: GeistColors.inkTertiary,
                                fontSize: 11,
                                fontFamily: 'monospace',
                              ),
                            ),
                          ),
                          if (d.time.isNotEmpty) ...[
                            const SizedBox(width: 8),
                            Text(
                              d.time,
                              style: const TextStyle(
                                color: GeistColors.inkTertiary,
                                fontSize: 11,
                              ),
                            ),
                          ],
                        ],
                      ),
                    ],
                  ),
                ),
                const SizedBox(width: 6),
                Icon(
                  widget.expanded ? Icons.expand_more : Icons.chevron_right,
                  size: 18,
                  color: GeistColors.inkTertiary,
                ),
              ],
            ),
          ),
        ),
        if (widget.expanded)
          Padding(
            padding: const EdgeInsets.fromLTRB(60, 0, 16, 12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                const Text(
                  '保存的密码',
                  style: TextStyle(
                    color: GeistColors.inkTertiary,
                    fontSize: 11,
                  ),
                ),
                Row(
                  children: [
                    Text(
                      d.password.isEmpty
                          ? '未保存'
                          : (_pwHidden ? '••••••' : d.password),
                      style: TextStyle(
                        color: d.password.isEmpty
                            ? GeistColors.inkTertiary
                            : GeistColors.ink,
                        fontSize: 12,
                        fontFamily: 'monospace',
                      ),
                    ),
                    if (d.password.isNotEmpty)
                      GeistIconButton(
                        icon: _pwHidden
                            ? Icons.visibility_off_outlined
                            : Icons.visibility_outlined,
                        tooltip: _pwHidden ? '显示密码' : '隐藏密码',
                        onPressed: () => setState(() => _pwHidden = !_pwHidden),
                      ),
                  ],
                ),
                const SizedBox(height: 8),
                const Text(
                  '备注',
                  style: TextStyle(
                    color: GeistColors.inkTertiary,
                    fontSize: 11,
                  ),
                ),
                const SizedBox(height: 2),
                Text(
                  d.note.isEmpty ? '—' : d.note,
                  style: const TextStyle(
                    color: GeistColors.inkSecondary,
                    fontSize: 12,
                  ),
                ),
                const SizedBox(height: 12),
                Text(
                  '连接历史 · ${d.connectCount} 次',
                  style: const TextStyle(
                    color: GeistColors.inkTertiary,
                    fontSize: 11,
                  ),
                ),
                for (final line in d.times.take(6))
                  Padding(
                    padding: const EdgeInsets.only(top: 2),
                    child: Text(
                      line,
                      style: const TextStyle(
                        color: GeistColors.inkSecondary,
                        fontSize: 11,
                        fontFamily: 'monospace',
                      ),
                    ),
                  ),
                const SizedBox(height: 10),
                Wrap(
                  spacing: 8,
                  runSpacing: 8,
                  children: [
                    GeistSmallButton(
                      text: '连接',
                      primary: true,
                      onPressed: widget.onConnectRequested,
                    ),
                    GeistSmallButton(
                      text: '编辑',
                      onPressed: widget.onEditRequested,
                    ),
                    GeistSmallButton(
                      text: '复制 ID',
                      onPressed: widget.onCopyRequested,
                    ),
                    GeistSmallButton(
                      text: '删除设备',
                      onPressed: widget.onDeleteRequested,
                    ),
                  ],
                ),
              ],
            ),
          ),
      ],
    );
  }
}

/// Add/edit dialog. The target is the identity key and is read-only once the
/// device exists; a different machine means a new device.
class _DeviceEditDialog extends StatefulWidget {
  final DeviceStore store;
  final DeviceRecord? device;

  const _DeviceEditDialog({required this.store, this.device});

  @override
  State<_DeviceEditDialog> createState() => _DeviceEditDialogState();
}

class _DeviceEditDialogState extends State<_DeviceEditDialog> {
  late final TextEditingController _name;
  late final TextEditingController _target;
  late final TextEditingController _password;
  late final TextEditingController _note;
  late String _group;

  bool get _editing => widget.device != null;

  @override
  void initState() {
    super.initState();
    final d = widget.device;
    _name = TextEditingController(text: d?.name ?? '');
    _target = TextEditingController(text: d?.target ?? '');
    _password = TextEditingController(text: d?.password ?? '');
    _note = TextEditingController(text: d?.note ?? '');
    _group = d?.group ?? '';
    // The save button depends on the target field, which is typed after the
    // dialog is built.
    _target.addListener(_onTargetChanged);
  }

  void _onTargetChanged() => setState(() {});

  @override
  void dispose() {
    _target.removeListener(_onTargetChanged);
    _name.dispose();
    _target.dispose();
    _password.dispose();
    _note.dispose();
    super.dispose();
  }

  List<String> get _groupChoices {
    final choices = <String>['', ...widget.store.groups];
    if (_group.isNotEmpty && !choices.contains(_group)) choices.add(_group);
    return choices;
  }

  Future<void> _save() async {
    final raw = _target.text.trim();
    if (raw.isEmpty) return;
    final target = DeviceStore.normalizeTarget(raw);
    final isId = DeviceStore.isDeviceId(raw);
    if (_editing) {
      await widget.store.updateDevice(
        widget.device!.key,
        name: _name.text.trim(),
        password: _password.text,
        group: _group,
        note: _note.text.trim(),
      );
    } else {
      await widget.store.addDevice(
        name: _name.text.trim(),
        target: target,
        isId: isId,
        password: _password.text,
        group: _group,
        note: _note.text.trim(),
      );
    }
    if (mounted) Navigator.of(context).pop();
  }

  @override
  Widget build(BuildContext context) {
    return Dialog(
      backgroundColor: Colors.transparent,
      insetPadding: const EdgeInsets.symmetric(horizontal: 20, vertical: 24),
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 400),
        child: Container(
          decoration: BoxDecoration(
            color: Colors.white,
            borderRadius: BorderRadius.circular(12),
            border: Border.all(color: GeistColors.line),
          ),
          padding: const EdgeInsets.all(20),
          child: SingleChildScrollView(
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  _editing ? '编辑设备' : '添加设备',
                  style: const TextStyle(
                    color: GeistColors.ink,
                    fontSize: 14,
                    fontWeight: FontWeight.w600,
                  ),
                ),
                const SizedBox(height: 14),
                const GeistFieldLabel('名称'),
                GeistTextField(controller: _name, hint: '可选，默认使用地址'),
                const SizedBox(height: 12),
                const GeistFieldLabel('设备 ID 或 IP 地址'),
                GeistTextField(
                  controller: _target,
                  hint: '482 916 305 或 192.168.1.23',
                  monospace: true,
                  readOnly: _editing,
                ),
                const SizedBox(height: 12),
                const GeistFieldLabel('密码'),
                GeistTextField(
                  controller: _password,
                  hint: '留空则每次连接时输入',
                  monospace: true,
                ),
                const SizedBox(height: 12),
                const GeistFieldLabel('分组'),
                Container(
                  height: 44,
                  padding: const EdgeInsets.symmetric(horizontal: 12),
                  decoration: BoxDecoration(
                    color: Colors.white,
                    borderRadius: BorderRadius.circular(6),
                    border: Border.all(color: GeistColors.line),
                  ),
                  child: DropdownButtonHideUnderline(
                    child: DropdownButton<String>(
                      value: _group,
                      isExpanded: true,
                      style: const TextStyle(
                        color: GeistColors.ink,
                        fontSize: 14,
                      ),
                      items: [
                        for (final group in _groupChoices)
                          DropdownMenuItem(
                            value: group,
                            child: Text(group.isEmpty ? '未分组' : group),
                          ),
                      ],
                      onChanged: (v) => setState(() => _group = v ?? ''),
                    ),
                  ),
                ),
                const SizedBox(height: 12),
                const GeistFieldLabel('备注'),
                GeistTextField(controller: _note, hint: '可选'),
                const SizedBox(height: 18),
                Row(
                  mainAxisAlignment: MainAxisAlignment.end,
                  children: [
                    GeistSmallButton(
                      text: '取消',
                      onPressed: () => Navigator.of(context).pop(),
                    ),
                    const SizedBox(width: 8),
                    GeistSmallButton(
                      text: '保存',
                      primary: true,
                      onPressed: _target.text.trim().isEmpty ? null : _save,
                    ),
                  ],
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _GroupNameDialog extends StatefulWidget {
  final DeviceStore store;
  final String? rename;

  const _GroupNameDialog({required this.store, this.rename});

  @override
  State<_GroupNameDialog> createState() => _GroupNameDialogState();
}

class _GroupNameDialogState extends State<_GroupNameDialog> {
  late final TextEditingController _name;

  @override
  void initState() {
    super.initState();
    _name = TextEditingController(text: widget.rename ?? '');
  }

  @override
  void dispose() {
    _name.dispose();
    super.dispose();
  }

  Future<void> _save() async {
    final rename = widget.rename;
    if (rename == null) {
      await widget.store.addGroup(_name.text);
    } else {
      await widget.store.renameGroup(rename, _name.text);
    }
    if (mounted) Navigator.of(context).pop();
  }

  @override
  Widget build(BuildContext context) {
    return Dialog(
      backgroundColor: Colors.transparent,
      insetPadding: const EdgeInsets.symmetric(horizontal: 24, vertical: 24),
      child: ConstrainedBox(
        constraints: const BoxConstraints(maxWidth: 320),
        child: Container(
          decoration: BoxDecoration(
            color: Colors.white,
            borderRadius: BorderRadius.circular(12),
            border: Border.all(color: GeistColors.line),
          ),
          padding: const EdgeInsets.all(20),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(
                widget.rename == null ? '新分组' : '重命名分组',
                style: const TextStyle(
                  color: GeistColors.ink,
                  fontSize: 14,
                  fontWeight: FontWeight.w600,
                ),
              ),
              const SizedBox(height: 14),
              GeistTextField(controller: _name, hint: '分组名称'),
              const SizedBox(height: 18),
              Row(
                mainAxisAlignment: MainAxisAlignment.end,
                children: [
                  GeistSmallButton(
                    text: '取消',
                    onPressed: () => Navigator.of(context).pop(),
                  ),
                  const SizedBox(width: 8),
                  GeistSmallButton(text: '保存', primary: true, onPressed: _save),
                ],
              ),
            ],
          ),
        ),
      ),
    );
  }
}
