import QtQuick
import QtQuick.Controls

// Geist-style button. primary = solid black, otherwise white with a hairline
// border that darkens on hover.
//
// Sizes are unified across the app: 34 (standard, matches form fields),
// 26 (compact, inside list rows) and 42 (large primary call to action).
Button {
    id: btn
    property bool primary: false
    hoverEnabled: true
    leftPadding: 14
    rightPadding: 14
    topPadding: 0
    bottomPadding: 0
    implicitHeight: 34
    font.pixelSize: 13
    font.weight: Font.Medium
    // The Material style reserves 6px insets on every side for its shadow,
    // which shrinks the painted surface away from the declared button size.
    // Geist buttons have no shadow, so drop the insets and let the background
    // fill the whole control.
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    contentItem: Text {
        text: btn.text
        color: btn.enabled ? (btn.primary ? "#ffffff" : Geist.ink) : Geist.inkTertiary
        font: btn.font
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
