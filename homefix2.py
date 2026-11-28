import io

p = 'control/qml/HomeView.qml'
t = io.open(p, encoding='utf-8').read()

start_anchor = '        // ---- Share card ----'
end_anchor = '        // ---- Connect card ----'
si = t.find(start_anchor)
ei = t.find(end_anchor)
assert si >= 0 and ei > si, 'card anchors'

new_card = '''        // ---- Share card ----
        // Three left-aligned rows: the allow-remote toggle, the device id and
        // the temporary password. Credentials render unconditionally - the
        // host persists its temporary password (rotating only on use), so the
        // cached copies in settings stay accurate while the backend is off.
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 8
            color: "#ffffff"
            border.color: Geist.line

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 4

                RowLayout {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 6

                    Text {
                        text: "共享本机"
                        color: Geist.ink
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }

                    Item { Layout.fillWidth: true }

                    Rectangle {
                        radius: 999
                        color: view.backend.running ? Geist.successBg : "#f5f5f5"
                        border.color: view.backend.running ? Geist.successLine : Geist.line
                        implicitWidth: statusRow.implicitWidth + 16
                        implicitHeight: 20

                        RowLayout {
                            id: statusRow
                            anchors.centerIn: parent
                            spacing: 5

                            StatusDot { dotColor: view.backend.running ? Geist.success : Geist.inkTertiary }

                            Text {
                                text: view.backend.statusText
                                color: view.backend.running ? Geist.successText : Geist.inkSecondary
                                font.pixelSize: 11
                            }
                        }
                    }
                }

                // Row 1: the toggle. It is persistent user intent - the shell
                // auto-starts the backend at launch while it is on.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Text {
                        text: "允许远控"
                        color: Geist.ink
                        font.pixelSize: 13
                        Layout.preferredWidth: 64
                    }

                    Switch {
                        id: allowSwitch
                        padding: 0
                        Component.onCompleted: checked = view.settings.savedAllowRemote
                        onCheckedChanged: {
                            if (checked === view.settings.savedAllowRemote)
                                return;
                            if (checked) {
                                if (!view.backend.available) {
                                    shareError.text = "未找到 remoteflash_host.exe，请把它与界面程序放在同一目录。";
                                    checked = false;
                                    return;
                                }
                                shareError.text = "";
                                view.settings.savedAllowRemote = true;
                                view.backend.start(view.settings.savedHostPort, view.settings.savedFps, view.settings.savedBitrate,
                                                   view.settings.savedCodecIndex === 0 ? "hevc" : "h264",
                                                   view.settings.savedMonitor, view.settings.savedAdaptive, view.settings.savedPermanentPassword,
                                                   view.settings.savedRelay, view.settings.savedForceRelay);
                            } else {
                                view.settings.savedAllowRemote = false;
                                view.backend.stop();
                            }
                        }
                    }

                    Item { Layout.fillWidth: true }
                }

                // Row 2: device id.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Text {
                        text: "设备 ID"
                        color: Geist.ink
                        font.pixelSize: 13
                        Layout.preferredWidth: 64
                    }

                    Text {
                        readonly property string raw: view.backend.deviceId.length > 0 ? view.backend.deviceId : view.settings.savedDeviceId
                        text: raw.length === 9 ? raw.slice(0, 3) + " " + raw.slice(3, 6) + " " + raw.slice(6) : (raw.length > 0 ? raw : "—")
                        color: Geist.ink
                        font.pixelSize: 18
                        font.weight: Font.Bold
                        font.family: "Consolas"
                        font.letterSpacing: 2
                    }

                    CopyLink {
                        copyText: view.backend.deviceId.length > 0 ? view.backend.deviceId : view.settings.savedDeviceId
                        visible: copyText.length > 0
                        onCopyRequested: view.copyRequested(copyText)
                    }

                    Item { Layout.fillWidth: true }
                }

                // Row 3: temporary password. Masking is cosmetic; copy always
                // carries the real password.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Text {
                        text: "临时密码"
                        color: Geist.ink
                        font.pixelSize: 13
                        Layout.preferredWidth: 64
                    }

                    Text {
                        readonly property string raw: view.backend.password.length > 0 ? view.backend.password : view.settings.savedTempPassword
                        text: raw.length === 0 ? "—" : (passwordHidden ? "••••••" : raw)
                        color: Geist.ink
                        font.pixelSize: 18
                        font.weight: Font.Bold
                        font.family: "Consolas"
                        font.letterSpacing: 4
                    }

                    CopyLink {
                        copyText: view.backend.password.length > 0 ? view.backend.password : view.settings.savedTempPassword
                        visible: copyText.length > 0
                        onCopyRequested: view.copyRequested(copyText)
                    }

                    GeistButton {
                        text: passwordHidden ? "显示" : "隐藏"
                        flat: true
                        visible: (view.backend.password.length > 0 ? view.backend.password : view.settings.savedTempPassword).length > 0
                        onClicked: passwordHidden = !passwordHidden
                    }

                    GeistButton {
                        // Burns the current temporary password immediately:
                        // the host rotates and prints the new one.
                        text: "刷新"
                        flat: true
                        enabled: view.backend.running
                        onClicked: view.backend.rotatePassword()
                    }

                    Item { Layout.fillWidth: true }
                }

                Text {
                    id: shareError
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    color: Geist.danger
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                }

                Item { Layout.fillHeight: true }
            }
        }

'''
t = t[:si] + new_card + t[ei:]
io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('HomeView ok')
