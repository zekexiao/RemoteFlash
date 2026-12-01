import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// Geist-style dropdown matching GeistField: same white hairline-bordered box,
// same 13px type, and a popup whose items render in the same font and ink
// colors instead of the Material defaults.
ComboBox {
    id: box
    hoverEnabled: true
    implicitHeight: 38
    font.pixelSize: 14

    contentItem: Text {
        leftPadding: 12
        rightPadding: 32
        text: box.displayText
        font: box.font
        color: Geist.ink
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    indicator: Text {
        text: "▾"
        color: Geist.inkTertiary
        font.pixelSize: 12
        anchors.right: parent.right
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
    }

    background: Rectangle {
        radius: 7
        color: box.enabled ? "#ffffff" : Geist.pageBg
        border.width: 1
        border.color: box.activeFocus || box.popup.visible ? Geist.accent : (box.hovered ? Geist.lineHover : Geist.line)
    }

    delegate: ItemDelegate {
        id: itemDelegate
        width: box.width
        implicitHeight: 38
        highlighted: box.highlightedIndex === index

        contentItem: Text {
            text: modelData
            font: box.font
            color: Geist.ink
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        background: Rectangle {
            color: itemDelegate.highlighted ? "#f0f6ff" : (itemDelegate.hovered ? Geist.pageBg : "#ffffff")
        }
    }

    popup: Popup {
        y: box.height + 2
        width: box.width
        implicitHeight: Math.min(contentItem.implicitHeight, 300)
        padding: 4

        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: box.popup.visible ? box.delegateModel : null
            currentIndex: box.highlightedIndex
            boundsBehavior: Flickable.StopAtBounds
        }

        background: Rectangle {
            radius: 6
            color: "#ffffff"
            border.width: 1
            border.color: Geist.line
        }
    }
}
