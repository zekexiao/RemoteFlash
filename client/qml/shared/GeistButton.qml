import QtQuick
import QtQuick.Controls

// Geist-style button. primary = solid black, otherwise white with a hairline
// border that darkens on hover.
Button {
    id: btn
    property bool primary: false
    hoverEnabled: true
    padding: 0
    implicitHeight: 34
    font.pixelSize: 13
    contentItem: Text {
        text: btn.text
        color: btn.enabled ? (btn.primary ? "#ffffff" : Geist.ink) : Geist.inkTertiary
        font.pixelSize: 13
        font.weight: Font.Medium
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        radius: 6
        color: !btn.enabled ? "#f5f5f5"
             : btn.primary ? (btn.pressed || btn.hovered ? "#383838" : "#000000")
             : (btn.pressed ? "#ededed" : btn.hovered ? "#f7f7f7" : "#ffffff")
        border.color: btn.primary ? "transparent" : (btn.hovered && btn.enabled ? Geist.lineHover : Geist.line)
    }
}
