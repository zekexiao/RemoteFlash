import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One device entry in the devices page list: the collapsed row (icon, name +
// group tag, target, last-connect time, hover quick-connect, chevron) plus
// the inline expanding detail (saved password, note, connection timestamps,
// edit/copy/delete actions). Model roles are injected as required properties
// by the repeater.
Rectangle {
    id: row

    required property string key
    required property string name        // display name (formatted)
    required property string rawName     // user-given name, possibly empty
    required property string target
    required property bool isId
    required property string password
    required property string group
    required property string note
    required property string time
    required property int connectCount
    required property var times

    property bool expanded: false
    property bool showDivider: true
    property bool pwHidden: true

    signal toggleExpand()
    signal connectRequested(string target, string password)
    signal editRequested()
    signal deleteRequested(real x, real y)
    signal copyRequested(string text)

    readonly property int rowHeight: 54
    implicitHeight: rowHeight + (expanded ? detailColumn.implicitHeight + 12 : 0)

    color: hoverHandler.containsMouse || expanded ? "#fafafa" : "#ffffff"
    radius: 0

    HoverHandler {
        id: hoverHandler
    }

    // ---- collapsed row ----
    RowLayout {
        id: collapsedRow
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        height: row.rowHeight
        spacing: 12

        Rectangle {
            width: 32
            height: 32
            radius: 7
            color: "#f5f5f5"
            border.color: Geist.line

            Image {
                anchors.centerIn: parent
                width: 16
                height: 16
                source: "icons/icon-device.svg"
                fillMode: Image.PreserveAspectFit
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 1

            RowLayout {
                spacing: 7

                Text {
                    text: row.name
                    color: Geist.ink
                    font.pixelSize: 13
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                    Layout.maximumWidth: 260
                }

                Rectangle {
                    visible: row.group.length > 0
                    radius: 999
                    color: "#f0f6ff"
                    implicitWidth: groupTagText.implicitWidth + 14
                    implicitHeight: 16

                    Text {
                        id: groupTagText
                        anchors.centerIn: parent
                        text: row.group
                        color: Geist.accent
                        font.pixelSize: 10
                    }
                }
            }

            Text {
                text: row.target
                color: Geist.inkTertiary
                font.pixelSize: 11
                font.family: "Consolas"
            }
        }

        Text {
            text: row.time
            color: Geist.inkTertiary
            font.pixelSize: 11
        }

        GeistButton {
            text: "连接"
            primary: true
            implicitHeight: 26
            implicitWidth: 52
            font.pixelSize: 12
            visible: hoverHandler.containsMouse && !row.expanded
            onClicked: row.connectRequested(row.target, row.password)
        }

        Image {
            source: "icons/icon-chevron.svg"
            width: 13
            height: 13
            rotation: row.expanded ? 90 : 0
            opacity: 0.6
            Behavior on rotation { NumberAnimation { duration: 120 } }
        }
    }

    MouseArea {
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: row.rowHeight
        cursorShape: Qt.PointingHandCursor
        // The quick-connect button handles its own clicks; this area covers
        // the rest of the row.
        z: -1
        onClicked: row.toggleExpand()
    }

    // ---- expanded detail ----
    ColumnLayout {
        id: detailColumn
        visible: row.expanded
        anchors.top: collapsedRow.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 60
        anchors.rightMargin: 16
        spacing: 0
        clip: true

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 28

            // left: password + note
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4

                Text {
                    text: "保存的密码"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                }

                RowLayout {
                    spacing: 4

                    Text {
                        text: row.password.length === 0 ? "未保存" : (row.pwHidden ? "••••••" : row.password)
                        color: row.password.length === 0 ? Geist.inkTertiary : Geist.ink
                        font.pixelSize: 12
                        font.family: "Consolas"
                    }

                    IconButton {
                        visible: row.password.length > 0
                        iconSource: row.pwHidden ? "icons/icon-eye-off.svg" : "icons/icon-eye.svg"
                        onClicked: row.pwHidden = !row.pwHidden
                    }
                }

                Text {
                    Layout.topMargin: 6
                    text: "备注"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                }

                Text {
                    text: row.note.length > 0 ? row.note : "—"
                    color: Geist.inkSecondary
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }
            }

            // right: connection timestamps
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3

                Text {
                    text: "连接历史 · " + row.connectCount + " 次"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                    Layout.bottomMargin: 1
                }

                Repeater {
                    model: row.times ? row.times.slice(0, 6) : []

                    Text {
                        required property string modelData
                        text: modelData
                        color: Geist.inkSecondary
                        font.pixelSize: 11
                        font.family: "Consolas"
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 10
            Layout.bottomMargin: 2
            spacing: 8

            GeistButton {
                text: "编辑"
                implicitHeight: 28
                implicitWidth: 62
                font.pixelSize: 12
                onClicked: row.editRequested()
            }

            GeistButton {
                text: "复制 ID"
                implicitHeight: 28
                implicitWidth: 72
                font.pixelSize: 12
                onClicked: row.copyRequested(row.target)
            }

            Item { Layout.fillWidth: true }

            GeistButton {
                id: deleteButton
                text: "删除设备"
                implicitHeight: 28
                implicitWidth: 76
                font.pixelSize: 12
                onClicked: row.deleteRequested(deleteButton.x + deleteButton.width / 2,
                                               deleteButton.y + deleteButton.height)
            }
        }
    }

    // hairline between rows
    Rectangle {
        visible: row.showDivider
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 16
        height: 1
        color: Geist.line
    }
}
