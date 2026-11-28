import io

path = 'mobile/flutter_app/lib/session_page.dart'
t = io.open(path, encoding='utf-8').read()

# 1. import
old = "import 'native_session.dart';"
new = "import 'native_session.dart';\nimport 'virtual_keyboard.dart';"
assert t.count(old) == 1, 'import anchor'
t = t.replace(old, new)

# 2. enum
old = 'enum InputMode { touch, mouse }'
new = 'enum InputMode { touch, mouse }\n\nenum KeyboardMode { ime, full, shortcuts }'
assert t.count(old) == 1, 'enum anchor'
t = t.replace(old, new)

# 3. state
old = '  bool _keyboardOn = false;'
new = ('  bool _keyboardOn = false;\n'
       '  KeyboardMode _kbMode = KeyboardMode.ime;\n'
       '  late final KeySender _keySender = KeySender((scan, down) => c.key(scan, down));')
assert t.count(old) == 1, 'state anchor'
t = t.replace(old, new)

# 4. replace toggle logic
old = '''  void _toggleKeyboard() {
    setState(() {
      _keyboardOn = !_keyboardOn;
      if (!_keyboardOn) {
        _keysFocus.unfocus();
        _keysController.clear();
        _typedSoFar = '';
      }
    });
    if (_keyboardOn) {
      // Focus first, then the keyboard settles itself: requesting focus
      // inside a post-frame callback is what actually raises the IME.
      WidgetsBinding.instance.addPostFrameCallback((_) {
        Future.delayed(const Duration(milliseconds: 150), () {
          if (mounted) _keysFocus.requestFocus();
        });
      });
    }
  }'''
new = '''  void _selectKeyboardMode(KeyboardMode mode) {
    setState(() {
      if (_keyboardOn && _kbMode == mode) {
        _keyboardOn = false;
        _keysFocus.unfocus();
        _keysController.clear();
        _typedSoFar = '';
        return;
      }
      _keyboardOn = true;
      _kbMode = mode;
      if (mode != KeyboardMode.ime) {
        _keysFocus.unfocus();
      }
    });
    if (mode == KeyboardMode.ime) {
      // Focus first, then the keyboard settles itself: requesting focus
      // inside a post-frame callback is what actually raises the IME.
      WidgetsBinding.instance.addPostFrameCallback((_) {
        Future.delayed(const Duration(milliseconds: 150), () {
          if (mounted) _keysFocus.requestFocus();
        });
      });
    }
  }

  String get _keyboardLabel {
    if (!_keyboardOn) return '键盘';
    switch (_kbMode) {
      case KeyboardMode.ime:
        return '手机键盘';
      case KeyboardMode.full:
        return '全键盘';
      case KeyboardMode.shortcuts:
        return '快捷键';
    }
  }'''
assert t.count(old) == 1, 'toggle anchor'
t = t.replace(old, new)

# 5. bar button -> popup menu
old = "                          _barButton(_keyboardOn ? '收起键盘' : '键盘', _toggleKeyboard),"
new = '''                          PopupMenuButton<KeyboardMode>(
                            tooltip: '键盘',
                            onSelected: _selectKeyboardMode,
                            itemBuilder: (context) => const [
                              PopupMenuItem(value: KeyboardMode.ime, child: Text('手机键盘')),
                              PopupMenuItem(value: KeyboardMode.full, child: Text('全键盘')),
                              PopupMenuItem(value: KeyboardMode.shortcuts, child: Text('快捷键')),
                            ],
                            child: Padding(
                              padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
                              child: Text(_keyboardLabel, style: const TextStyle(color: Colors.white, fontSize: 13)),
                            ),
                          ),'''
assert t.count(old) == 1, 'bar anchor'
t = t.replace(old, new)

io.open(path, 'w', encoding='utf-8', newline='\n').write(t)
print('part1 ok')
