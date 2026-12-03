import QtQuick
import QtQuick.Controls
import remoteflashmain

// Right-click menu for a user group on the devices page.
Popup {
    id: menu

    property string targetGroup: ""

    signal renameRequested(string name)
    signal deleteRequested(string name)

    padding: 4
    width: 132

    function openAt(group, x, y) {
        targetGroup = group;
        menu.x = x;
        menu.y = y;
        open();
    }

    background: Rectangle {
        color: "#ffffff"
        radius: 8
        border.color: Geist.line
    }

    Column {
        spacing: 0

        MenuItem {
            text: "重命名分组"
            font.pixelSize: 13
            width: menu.width - 8
            height: 36
            onTriggered: {
                const name = menu.targetGroup;
                menu.close();
                menu.renameRequested(name);
            }
        }

        MenuItem {
            text: "删除分组"
            font.pixelSize: 13
            width: menu.width - 8
            height: 36
            contentItem: Text {
                text: parent.text
                color: Geist.danger
                font: parent.font
                verticalAlignment: Text.AlignVCenter
            }
            onTriggered: {
                const name = menu.targetGroup;
                menu.close();
                menu.deleteRequested(name);
            }
        }
    }
}
