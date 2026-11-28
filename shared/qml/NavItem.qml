import QtQuick

// Sidebar navigation entry: rounded highlight when active, subtle hover.
Rectangle {
    id: nav
    property string text: ""
    property bool active: false
    signal clicked()
    implicitHeight: 32
    radius: 6
    color: nav.active ? "#f0f0f0" : (navMouse.containsMouse ? "#f7f7f7" : "transparent")

    Text {
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 10
        text: nav.text
        color: nav.active ? Geist.ink : Geist.inkSecondary
        font.pixelSize: 13
        font.weight: nav.active ? Font.Medium : Font.Normal
    }

    MouseArea {
        id: navMouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: nav.clicked()
    }
}
