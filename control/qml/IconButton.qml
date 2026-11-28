import QtQuick

// Small square icon button for credential actions (copy, eye, refresh).
Rectangle {
    id: btn

    property string iconSource: ""
    signal clicked()

    width: 26
    height: 26
    radius: 6
    color: mouse.containsMouse ? "#f0f0f0" : "transparent"

    Image {
        anchors.centerIn: parent
        width: 14
        height: 14
        source: btn.iconSource
        fillMode: Image.PreserveAspectFit
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: btn.clicked()
    }
}
