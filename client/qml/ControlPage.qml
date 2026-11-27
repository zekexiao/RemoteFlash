import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: page

    property string initialHost: ""
    property int initialPort: 47800
    property string initialPin: ""

    signal connectRequested(string host, int port, string pin)

    Settings {
        id: persisted
        category: "TypeFastClient"
        property string savedHost: ""
        property int savedPort: 47800
    }

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    Component.onCompleted: {
        addressField.text = initialHost.length > 0 ? initialHost : persisted.savedHost;
        clientPortField.text = initialHost.length > 0 ? String(initialPort) : String(persisted.savedPort);
        clientPinField.text = initialPin;
    }

    Rectangle {
        anchors.fill: parent
        radius: 14
        color: "#151b24"
        border.color: "#2c3542"

        ScrollView {
            id: scroll
            anchors.fill: parent
            anchors.margins: 12
            clip: true
            contentWidth: formColumn.implicitWidth
            contentHeight: formColumn.implicitHeight

        ColumnLayout {
            id: formColumn
            width: scroll.availableWidth
            spacing: 10

            Label {
                text: "远程控制"
                color: "#eef4fb"
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }

            Label {
                Layout.fillWidth: true
                text: "输入被控电脑显示的 IP 和 PIN。连接后此窗口会切换为远程桌面画面。"
                color: "#98a4b3"
                wrapMode: Text.WordWrap
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 8
                rowSpacing: 8

                Label { text: "主机地址"; color: "#c8d1dc" }
                TextField {
                    id: addressField
                    Layout.fillWidth: true
                    placeholderText: "例如 100.90.84.45 或 192.168.1.20"
                    selectByMouse: true
                }

                Label { text: "端口"; color: "#c8d1dc" }
                TextField {
                    id: clientPortField
                    Layout.fillWidth: true
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: IntValidator { bottom: 1; top: 65535 }
                    selectByMouse: true
                }

                Label { text: "配对 PIN"; color: "#c8d1dc" }
                TextField {
                    id: clientPinField
                    Layout.fillWidth: true
                    placeholderText: "6 位数字"
                    maximumLength: 6
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /\d{0,6}/ }
                    selectByMouse: true
                }
            }

            Label {
                id: clientError
                Layout.fillWidth: true
                color: "#ff8a80"
                wrapMode: Text.WordWrap
                visible: text.length > 0
            }

            Button {
                Layout.fillWidth: true
                text: "连接"
                highlighted: true
                enabled: addressField.text.trim().length > 0 && clientPinField.text.length === 6
                onClicked: {
                    const port = page.intFrom(clientPortField.text, 0);
                    if (port <= 0 || port > 65535) {
                        clientError.text = "端口必须是 1-65535。";
                        return;
                    }
                    clientError.text = "";
                    persisted.savedHost = addressField.text.trim();
                    persisted.savedPort = port;
                    page.connectRequested(addressField.text.trim(), port, clientPinField.text);
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.topMargin: 4
                radius: 10
                color: "#101720"
                border.color: "#26303d"
                implicitHeight: tipsColumn.implicitHeight + 16

                ColumnLayout {
                    id: tipsColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 9
                    spacing: 5

                    Label {
                        text: "连接提示"
                        color: "#d8e1eb"
                        font.weight: Font.DemiBold
                    }
                    Label {
                        Layout.fillWidth: true
                        text: "• PIN 在被控电脑的“共享本机”面板中显示\n• Alt+Tab、Win 键和系统全局热键无法穿过远程桌面\n• 窗口失去焦点时会自动释放已按下的键，避免粘键"
                        color: "#8f9baa"
                        wrapMode: Text.WordWrap
                        lineHeight: 1.2
                    }
                }
            }
        }
        }
    }
}
