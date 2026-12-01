import QtQuick
import QtQuick.Controls

// Geist-style button. primary = solid black, otherwise white with a hairline
// border that darkens on hover.
Button {
    id: btn
    property bool primary: false
    hoverEnabled: true
    leftPadding: 14
    rightPadding: 14
    topPadding: 0
    bottomPadding: 0
    implicitHeight: 38
    font.pixelSize: 14
    contentItem: Text {
        text: btn.text
        color: btn.enabled ? (btn.primary ? "#ffffff" : Geist.ink) : Geist.inkTertiary
        font.pixelSize: 14
        font.weight: Font.Medium
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        radius: 7
        color: !btn.enabled ? "#f5f5f5"
             : btn.primary ? (btn.pressed || btn.hovered ? "#383838" : "#000000")
             : (btn.pressed ? "#ededed" : btn.hovered ? "#f7f7f7" : "#ffffff")
        border.color: btn.primary ? "transparent" : (btn.hovered && btn.enabled ? Geist.lineHover : Geist.line)
    }
}
