import io

# 1. placeholderText -> hint on GeistField usages
for p in ['control/qml/HomeView.qml', 'control/qml/SettingsView.qml']:
    t = io.open(p, encoding='utf-8').read()
    n = t.count('placeholderText:')
    t = t.replace('placeholderText:', 'hint:')
    io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
    print(p, 'placeholder->hint x', n)

# 2. raw ComboBox -> GeistComboBox
for p in ['control/qml/SettingsView.qml', 'client/qml/RemoteView.qml']:
    t = io.open(p, encoding='utf-8').read()
    n = t.count('ComboBox {')
    t = t.replace('ComboBox {', 'GeistComboBox {')
    io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
    print(p, 'combobox x', n)

# 3. register in both CMake shared-qml lists
for p in ['control/CMakeLists.txt', 'client/CMakeLists.txt']:
    t = io.open(p, encoding='utf-8').read()
    old = '  GeistField.qml\n'
    new = '  GeistField.qml\n  GeistComboBox.qml\n'
    assert t.count(old) == 1, p + ' cmake anchor'
    t = t.replace(old, new)
    io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
    print(p, 'registered')
