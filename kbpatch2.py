import io

path = 'mobile/flutter_app/lib/session_page.dart'
t = io.open(path, encoding='utf-8').read()

# Insert the virtual keyboard / shortcuts panel into the Stack, right before
# the mouse-mode button strip so the strip still floats above it in mouse mode.
anchor = '                  // ----- mouse-mode button strip -----'
panel = '''                  // ----- virtual keyboard / shortcuts panel -----
                  if (_keyboardOn && _kbMode != KeyboardMode.ime)
                    Positioned(
                      bottom: 0,
                      left: 0,
                      right: 0,
                      child: _kbMode == KeyboardMode.full
                          ? VirtualKeyboard(sender: _keySender)
                          : ShortcutPanel(sender: _keySender),
                    ),

'''
assert t.count(anchor) == 1, 'strip anchor'
t = t.replace(anchor, panel + anchor)

io.open(path, 'w', encoding='utf-8', newline='\n').write(t)
print('part2 ok')
