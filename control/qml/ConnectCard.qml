import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Connect card: target/password entry, the connect action and the inline
// recent-connection list.
Rectangle {
    id: card

    required property var history      // DeviceModel

    property string initialTarget: ""
    property string initialPassword: ""

    signal connectRequested(string target, string password)
    signal manageRequested(string target, bool isId)

    function showError(message) {
        clientError.text = message;
    }

    radius: 10
    color: "#ffffff"
    border.color: Geist.line

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        anchors.leftMargin: 22
        anchors.rightMargin: 22
        spacing: 6

        Text {
            text: "远程控制"
            color: Geist.ink
            font.pixelSize: 14
            font.weight: Font.DemiBold
            Layout.bottomMargin: 10
        }

        FieldLabel { text: "设备 ID 或 IP 地址" }
        GeistField {
            id: addressField
            Layout.fillWidth: true
            hint: "482 916 305 或 192.168.1.23"
            font.family: "Consolas"
            selectByMouse: true
            text: card.initialTarget
        }

        Item { height: 4 }

        FieldLabel { text: "密码" }
        GeistField {
            id: clientPasswordField
            Layout.fillWidth: true
            hint: "临时或长期密码"
            font.family: "Consolas"
            maximumLength: 32
            selectByMouse: true
            text: card.initialPassword
        }

        Item { height: 6 }

        GeistButton {
            Layout.fillWidth: true
            implicitHeight: 42
            text: "连接"
            primary: true
            font.pixelSize: 15
            enabled: addressField.text.trim().length > 0 && clientPasswordField.text.length >= 4
            onClicked: {
                clientError.text = "";
                card.connectRequested(addressField.text.trim(), clientPasswordField.text);
            }
        }

        Text {
            id: clientError
            Layout.fillWidth: true
            color: Geist.danger
            font.pixelSize: 12
            wrapMode: Text.WordWrap
            visible: text.length > 0
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 10
            height: 1
            color: Geist.line
            visible: card.history.count > 0
        }

        Text {
            Layout.topMargin: 8
            text: "最近连接"
            color: Geist.inkTertiary
            font.pixelSize: 11
            visible: card.history.count > 0
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: 2
            clip: true
            spacing: 1
            visible: card.history.count > 0
            model: card.history

            delegate: RecentConnectionRow {
                onSelectRequested: function(target, password) {
                    addressField.text = target;
                    clientPasswordField.text = password;
                }
                onManageRequested: function(target, isId) {
                    card.manageRequested(target, isId);
                }
            }
        }

        Item { Layout.fillHeight: true; visible: card.history.count === 0 }
    }
}
