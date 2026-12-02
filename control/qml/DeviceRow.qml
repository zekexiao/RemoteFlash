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
    required property bool managed
    required property string time
    required property int connectCount
    required property var times
    required property int index  // injected by the repeaters

    property bool expanded: false
    property bool showDivider: true
    property bool pwHidden: true

    signal toggleExpand()
    signal connectRequested(string target, string password)
    signal editRequested()
    signal deleteRequested(real x, real y)
    signal copyRequested(string text)

    readonly property int rowHeight: 58
    implicitHeight: rowHeight + (expanded ? detailColumn.implicitHeight + 12 : 0)

    color: hoverHandler.hovered || expanded ? "#fafafa" : "#ffffff"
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
            width: 34
            height: 34
            radius: 8
            color: "#f5f5f5"
            border.color: Geist.line

            Image {
                anchors.centerIn: parent
                width: 17
                height: 17
                source: "icons/icon-device.svg"
                fillMode: Image.PreserveAspectFit
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 1

            RowLayout {
                Layout.fillWidth: true
                spacing: 7

                // The name takes the free width (capped for readability) and
                // the group tag is pinned to the column's right edge, so rows
                // with long and short names keep their tags and trailing
                // controls on the same vertical line.
                Text {
                    text: row.name
                    color: Geist.ink
                    font.pixelSize: 13
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                    Layout.maximumWidth: 260
                }

                Item { Layout.fillWidth: true }

                Rectangle {
                    visible: row.group.length > 0
                    radius: 999
                    color: "#f0f6ff"
                    implicitWidth: groupTagText.implicitWidth + 16
                    implicitHeight: 18

                    Text {
                        id: groupTagText
                        anchors.centerIn: parent
                        text: row.group
                        color: Geist.accent
                        font.pixelSize: 11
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

        // Fixed slot: "今天 09:12" and "2026-12-02 09:12" have different
        // natural widths, which would shift the button and chevron per row.
        Text {
            text: row.time
            color: Geist.inkTertiary
            font.pixelSize: 11
            Layout.preferredWidth: 112
            Layout.minimumWidth: 112
            horizontalAlignment: Text.AlignRight
        }

        // The quick-connect button keeps its layout slot while hidden so the
        // chevron does not jump when the pointer enters the row.
        GeistButton {
            text: "连接"
            primary: true
            implicitHeight: 26
            implicitWidth: 52
            font.pixelSize: 12
            opacity: hoverHandler.hovered && !row.expanded ? 1 : 0
            enabled: hoverHandler.hovered && !row.expanded
            Behavior on opacity { NumberAnimation { duration: 90 } }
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
                implicitHeight: 34
                implicitWidth: 70
                font.pixelSize: 13
                onClicked: row.editRequested()
            }

            GeistButton {
                text: "复制 ID"
                implicitHeight: 34
                implicitWidth: 82
                font.pixelSize: 13
                onClicked: row.copyRequested(row.target)
            }

            Item { Layout.fillWidth: true }

            GeistButton {
                id: deleteButton
                text: "删除设备"
                implicitHeight: 34
                implicitWidth: 88
                font.pixelSize: 13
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
