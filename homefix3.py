import io

# SettingsView: permanent password moves here from the home card.
p = 'control/qml/SettingsView.qml'
t = io.open(p, encoding='utf-8').read()

# state property
old = '''    required property var settings  // persisted Settings object
    required property var backend   // HostProcess (disables port while running)'''
new = '''    required property var settings  // persisted Settings object
    required property var backend   // HostProcess (disables port while running)
    property bool permPasswordHidden: true'''
assert t.count(old) == 1, 'props anchor'
t = t.replace(old, new)

# load
old = '''        forceRelayBox.checked = settings.savedForceRelay;
    }'''
new = '''        forceRelayBox.checked = settings.savedForceRelay;
        permPasswordField.text = settings.savedPermanentPassword;
    }'''
assert t.count(old) == 1, 'load anchor'
t = t.replace(old, new)

# apply: write the permanent password live as well; invalid lengths keep the
# old value (the field's own hint explains the constraint).
old = '''        settings.savedForceRelay = forceRelayBox.checked;
    }'''
new = '''        settings.savedForceRelay = forceRelayBox.checked;
        const perm = permPasswordField.text;
        if ((perm.length === 0 || perm.length >= 4) && perm !== settings.savedPermanentPassword) {
            settings.savedPermanentPassword = perm;
            backend.setPermanentPasswordLive(perm);
        }
    }'''
assert t.count(old) == 1, 'apply anchor'
t = t.replace(old, new)

# UI: insert into the share card grid after the codec row, plus hide toggle.
# The grid is 2 columns; the password row spans both.
old = '''                        FieldLabel { text: "编码" }
                        GeistComboBox {
                            id: codecBox
                            Layout.fillWidth: true
                            implicitHeight: 34
                            font.pixelSize: 13
                            model: ["HEVC（推荐）", "H.264"]
                        }
                    }'''
new = '''                        FieldLabel { text: "编码" }
                        GeistComboBox {
                            id: codecBox
                            Layout.fillWidth: true
                            implicitHeight: 34
                            font.pixelSize: 13
                            model: ["HEVC（推荐）", "H.264"]
                        }

                        FieldLabel { text: "长期密码" }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            GeistField {
                                id: permPasswordField
                                Layout.fillWidth: true
                                hint: "4-32 个字符，留空则不启用"
                                font.family: "Consolas"
                                maximumLength: 32
                                echoMode: view.permPasswordHidden ? TextInput.Password : TextInput.Normal
                                selectByMouse: true
                            }

                            GeistButton {
                                text: view.permPasswordHidden ? "显示" : "隐藏"
                                flat: true
                                onClicked: view.permPasswordHidden = !view.permPasswordHidden
                            }
                        }
                    }'''
assert t.count(old) == 1, 'grid anchor'
t = t.replace(old, new)

io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('SettingsView ok')
