import QtQuick

// Sidebar navigation entry: optional leading icon, rounded highlight when
// active, subtle hover.
Rectangle {
    id: nav
    property string text: ""
    property string iconSource: ""
    property bool active: false
    signal clicked()
    implicitHeight: 34
    radius: 7
    color: nav.active ? "#f0f0f0" : (navMouse.containsMouse ? "#f7f7f7" : "transparent")

    Image {
        id: icon
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 10
        width: 15
        height: 15
        source: nav.iconSource
        fillMode: Image.PreserveAspectFit
        visible: nav.iconSource.length > 0
        opacity: nav.active ? 1.0 : 0.75
    }

    Text {
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: nav.iconSource.length > 0 ? 33 : 10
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
