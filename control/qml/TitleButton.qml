import QtQuick

// Titlebar system button: a flat hit area with hover feedback. The glyphs are
// drawn with primitives rather than text so no font fallback is involved.
Rectangle {
    id: btn

    // "minimize" | "maximize" | "restore" | "close"
    property string kind: ""
    property color hoverColor: "#f0f0f0"
    property color hoverTextColor: "#171717"

    signal clicked()

    readonly property color glyphColor: mouse.containsMouse ? btn.hoverTextColor : "#666666"

    width: 46
    color: mouse.containsMouse ? btn.hoverColor : "transparent"

    // minimize: a short horizontal dash
    Rectangle {
        visible: btn.kind === "minimize"
        anchors.centerIn: parent
        width: 10
        height: 1.5
        color: btn.glyphColor
    }

    // maximize: a square outline
    Rectangle {
        visible: btn.kind === "maximize"
        anchors.centerIn: parent
        width: 10
        height: 10
        color: "transparent"
        border.color: btn.glyphColor
        border.width: 1.5
    }

    // restore: two overlapping square outlines
    Item {
        visible: btn.kind === "restore"
        anchors.centerIn: parent
        width: 12
        height: 12

        Rectangle {
            x: 3
            y: 0
            width: 8
            height: 8
            color: "transparent"
            border.color: btn.glyphColor
            border.width: 1.5
        }

        Rectangle {
            x: 0
            y: 4
            width: 8
            height: 8
            color: btn.color === "transparent" ? "#ffffff" : btn.color
            border.color: btn.glyphColor
            border.width: 1.5
        }
    }

    // close: an X from two rotated bars
    Item {
        visible: btn.kind === "close"
        anchors.centerIn: parent
        width: 12
        height: 12

        Rectangle {
            anchors.centerIn: parent
            width: 13
            height: 1.5
            color: btn.glyphColor
            rotation: 45
        }

        Rectangle {
            anchors.centerIn: parent
            width: 13
            height: 1.5
            color: btn.glyphColor
            rotation: -45
        }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        onClicked: btn.clicked()
    }
}
