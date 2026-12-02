import QtQuick

// Geist-style toggle switch. Stateless: every press reports toggled() and the
// caller owns `checked`, so an external binding keeps working. Compact enough
// for toolbar rows (36x20).
Item {
    id: sw
    property bool checked: false

    implicitWidth: 36
    implicitHeight: 20

    signal toggled()

    Rectangle {
        id: track
        anchors.fill: parent
        radius: height / 2
        color: !sw.enabled ? "#f5f5f5" : (sw.checked ? Geist.accent : "#e5e5e5")
        border.width: sw.checked ? 0 : 1
        border.color: "#d1d1d6"
        Behavior on color { ColorAnimation { duration: 130 } }
    }

    Rectangle {
        id: knob
        width: 16
        height: 16
        radius: 8
        x: sw.checked ? sw.width - width - 2 : 2
        y: (sw.height - height) / 2
        color: sw.enabled ? "#ffffff" : "#fafafa"
        Behavior on x { NumberAnimation { duration: 150; easing.type: Easing.OutCubic } }
    }

    MouseArea {
        anchors.fill: parent
        enabled: sw.enabled
        cursorShape: Qt.PointingHandCursor
        onClicked: sw.toggled()
    }
}
