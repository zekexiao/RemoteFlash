import QtQuick

// Sidebar navigation entry: optional leading icon, rounded highlight when
// active, subtle hover.
Rectangle {
    id: nav
    property string text: ""
    property string iconSource: ""
    property bool active: false
    signal clicked()
    implicitHeight: 40
    radius: 8
    color: nav.active ? "#f0f0f0" : (navMouse.containsMouse ? "#f7f7f7" : "transparent")

    Image {
        id: icon
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 11
        width: 17
        height: 17
        source: nav.iconSource
        fillMode: Image.PreserveAspectFit
        visible: nav.iconSource.length > 0
        opacity: nav.active ? 1.0 : 0.75
    }

    Text {
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: nav.iconSource.length > 0 ? 37 : 11
        text: nav.text
        color: nav.active ? Geist.ink : Geist.inkSecondary
        font.pixelSize: 14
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
