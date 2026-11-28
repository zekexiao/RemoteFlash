import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// History page: past connection targets, newest first. One-click reconnect
// with the stored password, single-entry removal and clear-all.
Item {
    id: view

    required property var model  // HistoryModel

    signal connectRequested(string target, string password)

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        anchors.leftMargin: 20 + 128
        spacing: 12

        RowLayout {
            Layout.fillWidth: true

            Text {
                text: "连接历史"
                color: Geist.ink
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }

            Item { Layout.fillWidth: true }

            GeistButton {
                text: "清空"
                implicitWidth: 64
                implicitHeight: 28
                visible: view.model.count > 0
                onClicked: view.model.clearAll()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height: 1
            color: Geist.line
        }

        Text {
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            text: "暂无连接记录"
            color: Geist.inkTertiary
            font.pixelSize: 13
            visible: view.model.count === 0
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 8
            visible: view.model.count > 0
            model: view.model

            delegate: Rectangle {
                required property string target
                required property string password
                required property bool isId
                required property string time
                required property int index

                width: ListView.view.width
                height: 54
                radius: 8
                color: "#ffffff"
                border.color: Geist.line

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 14
                    anchors.rightMargin: 10
                    spacing: 8

                    ColumnLayout {
                        spacing: 2

                        Text {
                            text: target
                            color: Geist.ink
                            font.pixelSize: 14
                            font.weight: Font.Medium
                            font.family: "Consolas"
                        }

                        Text {
                            text: (isId ? "设备 ID" : "IP 直连") + " · " + time
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }
                    }

                    Item { Layout.fillWidth: true }

                    GeistButton {
                        text: "连接"
                        primary: true
                        implicitWidth: 60
                        implicitHeight: 28
                        onClicked: view.connectRequested(target, password)
                    }

                    Text {
                        text: "×"
                        color: Geist.inkTertiary
                        font.pixelSize: 16
                        Layout.leftMargin: 2

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: view.model.removeAt(index)
                        }
                    }
                }
            }
        }
    }
}
