import QtQuick

// "复制" text link that flashes "已复制" for a moment after being clicked.
// The actual clipboard write is delegated to the owner because QML needs a
// hidden TextEdit to do it.
Text {
    id: link
    property string copyText: ""
    signal copyRequested()

    text: timer.running ? "已复制" : "复制"
    color: timer.running ? Geist.successText : Geist.accent
    font.pixelSize: 12

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: {
            link.copyRequested();
            timer.restart();
        }
    }

    Timer {
        id: timer
        interval: 1500
    }
}
