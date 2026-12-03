import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// One recent-connection row: click fills the connect form, the hover action
// promotes the connection to a managed device.
Rectangle {
    id: row

    required property string target
    required property string password
    required property string time
    required property bool isId
    required property bool managed

    signal selectRequested(string target, string password)
    signal manageRequested(string target, bool isId)

    width: ListView.view.width
    height: 32
    radius: 7
    color: recentMouse.containsMouse ? "#f5f5f5" : "transparent"

    // HoverHandler stays hovered over the child button, unlike a MouseArea
    // under another hover-accepting item.
    HoverHandler { id: rowHover }

    MouseArea {
        id: recentMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: row.selectRequested(row.target, row.password)
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        spacing: 8

        Text {
            text: row.target
            color: Geist.inkSecondary
            font.pixelSize: 12
            font.family: "Consolas"
            elide: Text.ElideRight
        }

        Item { Layout.fillWidth: true }

        // The timestamp and the save action share one slot: hovering swaps
        // the time for "添加" so the row does not need extra width. "已添加"
        // confirms that the connection is already a managed device.
        Item {
            Layout.preferredWidth: 96
            Layout.fillHeight: true

            Text {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: row.time
                color: Geist.inkTertiary
                font.pixelSize: 11
                opacity: rowHover.hovered ? 0 : 1
            }

            GeistButton {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                implicitWidth: 52
                implicitHeight: 26
                text: "添加"
                font.pixelSize: 12
                visible: rowHover.hovered && !row.managed
                onClicked: row.manageRequested(row.target, row.isId)
            }

            Text {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: "已添加"
                color: Geist.inkTertiary
                font.pixelSize: 10
                visible: rowHover.hovered && row.managed
            }
        }
    }
}
