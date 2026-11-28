import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Settings page: two cards side by side (share / connect). Values load from
// the persisted Settings object when the page opens and are written back by
// applyValues(), which the shell calls when navigating away.
Item {
    id: view

    required property var settings  // persisted Settings object
    required property var backend   // HostProcess (disables port while running)
    property bool permPasswordHidden: true

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    function loadValues() {
        hostPortField.text = String(settings.savedHostPort);
        fpsField.text = String(settings.savedFps);
        bitrateField.text = String(settings.savedBitrate);
        monitorField.text = String(settings.savedMonitor);
        codecBox.currentIndex = settings.savedCodecIndex;
        adaptiveBox.checked = settings.savedAdaptive;
        clientPortField.text = String(settings.savedClientPort);
        relayField.text = settings.savedRelay;
        forceRelayBox.checked = settings.savedForceRelay;
        permPasswordField.text = settings.savedPermanentPassword;
    }

    function applyValues() {
        settings.savedHostPort = intFrom(hostPortField.text, 47800);
        settings.savedClientPort = intFrom(clientPortField.text, 47800);
        settings.savedFps = intFrom(fpsField.text, 144);
        settings.savedBitrate = intFrom(bitrateField.text, 30);
        settings.savedMonitor = intFrom(monitorField.text, 0);
        settings.savedCodecIndex = codecBox.currentIndex;
        settings.savedAdaptive = adaptiveBox.checked;
        settings.savedRelay = relayField.text.trim();
        settings.savedForceRelay = forceRelayBox.checked;
        const perm = permPasswordField.text;
        if ((perm.length === 0 || perm.length >= 4) && perm !== settings.savedPermanentPassword) {
            settings.savedPermanentPassword = perm;
            backend.setPermanentPasswordLive(perm);
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        anchors.leftMargin: 20 + 128
        spacing: 12

        Text {
            Layout.fillWidth: true
            text: "设置"
            color: Geist.ink
            font.pixelSize: 16
            font.weight: Font.DemiBold
        }

        Rectangle {
            Layout.fillWidth: true
            height: 1
            color: Geist.line
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: 8
                color: "#ffffff"
                border.color: Geist.line

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 8

                    Text {
                        text: "共享"
                        color: Geist.ink
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        Layout.bottomMargin: 2
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 10
                        rowSpacing: 8

                        FieldLabel { text: "端口" }
                        GeistField {
                            id: hostPortField
                            Layout.fillWidth: true
                            enabled: !view.backend.running
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 65535 }
                        }

                        FieldLabel { text: "帧率上限" }
                        GeistField {
                            id: fpsField
                            Layout.fillWidth: true
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 1000 }
                        }

                        FieldLabel { text: "码率上限 (Mbps)" }
                        GeistField {
                            id: bitrateField
                            Layout.fillWidth: true
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 500 }
                        }

                        FieldLabel { text: "显示器编号" }
                        GeistField {
                            id: monitorField
                            Layout.fillWidth: true
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 0; top: 64 }
                        }

                        FieldLabel { text: "编码" }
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
                    }

                    CheckBox {
                        id: adaptiveBox
                        text: "自适应码率和帧率（推荐）"
                        font.pixelSize: 12
                    }

                    Item { Layout.fillHeight: true }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: 8
                color: "#ffffff"
                border.color: Geist.line

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 8

                    Text {
                        text: "连接"
                        color: Geist.ink
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                        Layout.bottomMargin: 2
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 10
                        rowSpacing: 8

                        FieldLabel { text: "默认端口" }
                        GeistField {
                            id: clientPortField
                            Layout.fillWidth: true
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 65535 }
                        }

                        FieldLabel { text: "中继服务器" }
                        GeistField {
                            id: relayField
                            Layout.fillWidth: true
                            hint: "可选，主机名或 IP"
                            font.family: "Consolas"
                            selectByMouse: true
                        }
                    }

                    CheckBox {
                        id: forceRelayBox
                        text: "强制中继模式"
                        font.pixelSize: 12
                    }

                    Text {
                        Layout.fillWidth: true
                        text: "填了中继地址后：共享侧自动注册，连接侧直连失败时自动走中继，打洞成功后自动升级为直连。强制中继模式下所有流量经过中继，不尝试直连和打洞。"
                        color: Geist.inkTertiary
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }

                    Item { Layout.fillHeight: true }
                }
            }
        }
    }
}
