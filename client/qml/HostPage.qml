import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import TypeFast

Item {
    id: page

    Settings {
        id: persisted
        category: "TypeFastHost"
        property int savedHostPort: 47800
        property int savedFps: 144
        property int savedBitrate: 30
        property int savedMonitor: 0
        property int savedCodecIndex: 0
        property bool savedAdaptive: true
    }

    HostProcess {
        id: hostBackend
    }

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    Component.onCompleted: {
        hostPortField.text = String(persisted.savedHostPort);
        fpsField.text = String(persisted.savedFps);
        bitrateField.text = String(persisted.savedBitrate);
        monitorField.text = String(persisted.savedMonitor);
        codecBox.currentIndex = persisted.savedCodecIndex;
        adaptiveBox.checked = persisted.savedAdaptive;
    }

    Rectangle {
        anchors.fill: parent
        radius: 14
        color: "#151b24"
        border.color: hostBackend.running ? "#2d6a4f" : "#2c3542"

        ScrollView {
            id: scroll
            anchors.fill: parent
            anchors.margins: 18
            clip: true
            contentWidth: hostColumn.implicitWidth
            contentHeight: hostColumn.implicitHeight

            ColumnLayout {
                id: hostColumn
                width: Math.max(680, scroll.availableWidth)
                spacing: 11

                RowLayout {
                    Layout.fillWidth: true

                    Label {
                        text: "共享本机"
                        color: "#eef4fb"
                        font.pixelSize: 22
                        font.weight: Font.DemiBold
                    }

                    Item { Layout.fillWidth: true }

                    Rectangle {
                        width: 9
                        height: 9
                        radius: 5
                        color: hostBackend.running ? "#52d273" : "#687482"
                    }

                    Label {
                        text: hostBackend.statusText
                        color: hostBackend.running ? "#8ee6a8" : "#98a4b3"
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: "本机 IP：" + (hostBackend.localAddresses.length > 0 ? hostBackend.localAddresses : "未检测到可用 IPv4 地址")
                    color: "#c8d1dc"
                    wrapMode: Text.WordWrap
                }

                Rectangle {
                    Layout.fillWidth: true
                    radius: 10
                    color: "#0f2b33"
                    border.color: "#1f5965"
                    implicitHeight: pinRow.implicitHeight + 16
                    visible: hostBackend.pin.length > 0

                    RowLayout {
                        id: pinRow
                        anchors.centerIn: parent
                        spacing: 12

                        Label {
                            text: "配对 PIN"
                            color: "#9fdce8"
                        }
                        Label {
                            text: hostBackend.pin
                            color: "#ffffff"
                            font.pixelSize: 28
                            font.weight: Font.Bold
                            font.letterSpacing: 5
                        }
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: 4
                    columnSpacing: 8
                    rowSpacing: 9

                    Label { text: "端口"; color: "#c8d1dc" }
                    TextField {
                        id: hostPortField
                        Layout.fillWidth: true
                        enabled: !hostBackend.running
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; top: 65535 }
                    }

                    Label { text: "帧率"; color: "#c8d1dc" }
                    TextField {
                        id: fpsField
                        Layout.fillWidth: true
                        enabled: !hostBackend.running
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; top: 1000 }
                    }

                    Label { text: "码率上限"; color: "#c8d1dc" }
                    TextField {
                        id: bitrateField
                        Layout.fillWidth: true
                        enabled: !hostBackend.running
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; top: 500 }
                    }

                    Label { text: "显示器"; color: "#c8d1dc" }
                    TextField {
                        id: monitorField
                        Layout.fillWidth: true
                        enabled: !hostBackend.running
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 0; top: 64 }
                    }

                    Label { text: "编码"; color: "#c8d1dc" }
                    ComboBox {
                        id: codecBox
                        Layout.fillWidth: true
                        enabled: !hostBackend.running
                        model: ["HEVC（推荐）", "H.264"]
                    }

                    Label { text: "PIN"; color: "#c8d1dc" }
                    TextField {
                        id: hostPinField
                        Layout.fillWidth: true
                        enabled: !hostBackend.running
                        placeholderText: "留空随机"
                        maximumLength: 6
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: RegularExpressionValidator { regularExpression: /\d{0,6}/ }
                    }
                }

                CheckBox {
                    id: adaptiveBox
                    enabled: !hostBackend.running
                    text: "自适应码率和帧率（推荐）"
                }

                Label {
                    id: hostError
                    Layout.fillWidth: true
                    color: "#ff8a80"
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 9

                    Button {
                        Layout.fillWidth: true
                        text: hostBackend.running ? "停止共享" : "开始共享"
                        highlighted: !hostBackend.running
                        onClicked: {
                            if (hostBackend.running) {
                                hostBackend.stop();
                                return;
                            }
                            const port = page.intFrom(hostPortField.text, 0);
                            const fps = page.intFrom(fpsField.text, 0);
                            const bitrate = page.intFrom(bitrateField.text, 0);
                            const monitor = page.intFrom(monitorField.text, -1);
                            if (port <= 0 || port > 65535 || fps <= 0 || bitrate <= 0 || monitor < 0 ||
                                (hostPinField.text.length !== 0 && hostPinField.text.length !== 6)) {
                                hostError.text = "请检查端口、帧率、码率、显示器编号和 PIN（PIN 可留空或为 6 位数字）。";
                                return;
                            }
                            hostError.text = "";
                            persisted.savedHostPort = port;
                            persisted.savedFps = fps;
                            persisted.savedBitrate = bitrate;
                            persisted.savedMonitor = monitor;
                            persisted.savedCodecIndex = codecBox.currentIndex;
                            persisted.savedAdaptive = adaptiveBox.checked;
                            hostBackend.start(port, fps, bitrate, codecBox.currentIndex === 0 ? "hevc" : "h264",
                                              monitor, adaptiveBox.checked, hostPinField.text);
                        }
                    }

                    Button {
                        text: "清空日志"
                        onClicked: hostBackend.clearLog()
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: hostBackend.available
                          ? "首次在另一台电脑连接前，请在 Windows 防火墙中允许 UDP 入站端口。"
                          : "未找到 tf_host.exe。发布时请把它与界面程序放在同一目录，或保持 build/win-release 下的目录结构。"
                    color: "#8f9baa"
                    wrapMode: Text.WordWrap
                }

                Label {
                    text: "后台日志（最新在上）"
                    color: "#c8d1dc"
                    font.weight: Font.DemiBold
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 145
                    radius: 8
                    color: "#0b0f14"
                    border.color: "#26303d"

                    ScrollView {
                        anchors.fill: parent
                        anchors.margins: 7

                        TextArea {
                            readOnly: true
                            text: hostBackend.logText
                            color: "#aeb8c5"
                            font.family: "Consolas"
                            font.pixelSize: 11
                            wrapMode: TextEdit.NoWrap
                            background: null
                        }
                    }
                }
            }
        }
    }
}
