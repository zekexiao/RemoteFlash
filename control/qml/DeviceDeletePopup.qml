import QtQuick
import QtQuick.Controls
import remoteflashmain

// Delete confirmation popup, positioned next to the row's delete button.
Popup {
    id: popup

    property string targetKey: ""

    signal confirmed(string key)

    padding: 10
    width: 196
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    function openAt(key, x, y) {
        targetKey = key;
        popup.x = Math.max(8, Math.min(x - popup.width / 2, popup.parent.width - popup.width - 12));
        popup.y = y + 6;
        open();
    }

    background: Rectangle {
        color: "#ffffff"
        radius: 8
        border.color: Geist.line
    }

    contentItem: Column {
        spacing: 10

        Text {
            text: "删除该设备？"
            color: Geist.ink
            font.pixelSize: 12
        }

        Row {
            spacing: 8
            anchors.right: parent.right

            GeistButton {
                text: "取消"
                implicitHeight: 34
                implicitWidth: 66
                font.pixelSize: 13
                onClicked: popup.close()
            }

            GeistButton {
                text: "删除"
                primary: true
                implicitHeight: 34
                implicitWidth: 66
                font.pixelSize: 13
                onClicked: {
                    const key = popup.targetKey;
                    popup.close();
                    popup.confirmed(key);
                }
            }
        }
    }
}
