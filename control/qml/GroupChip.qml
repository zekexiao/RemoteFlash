import QtQuick
import QtQuick.Controls

// Filter chip in the devices page group row: pill with label + count. Custom
// (user-created) groups emit menuRequested on right-click; the ghost variant
// is the dashed "+ new group" affordance.
Rectangle {
    id: chip

    property string label: ""
    property int count: -1
    property bool active: false
    property bool custom: false
    property bool ghost: false

    signal clicked()
    // Positions are the mouse point inside this chip; the caller maps them.
    signal menuRequested(real x, real y)

    implicitHeight: 26
    implicitWidth: row.implicitWidth + 22
    radius: 13
    color: chip.active ? Geist.ink : (chip.ghost ? "transparent" : "#ffffff")
    border.color: chip.active ? Geist.ink : Geist.line
    border.width: 1

    Rectangle {
        // dashed-border emulation for the ghost chip is not worth custom
        // painting; the lighter border + grey text reads dashed enough.
        visible: false
    }

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 5

        Text {
            text: chip.label
            color: chip.active ? "#ffffff" : (chip.ghost ? Geist.inkTertiary : Geist.inkSecondary)
            font.pixelSize: 12
        }

        Text {
            visible: chip.count >= 0
            text: chip.count
            color: chip.active ? "#aaaaaa" : Geist.inkTertiary
            font.pixelSize: 10
        }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: function(mouse) {
            if (mouse.button === Qt.LeftButton)
                chip.clicked();
            else if (mouse.button === Qt.RightButton && chip.custom)
                chip.menuRequested(mouse.x, mouse.y);
        }
    }
}
