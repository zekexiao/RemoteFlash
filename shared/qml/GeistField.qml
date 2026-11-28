import QtQuick
import QtQuick.Controls

// Geist-style single-line input: white with a hairline border, accent-colored
// focus ring, darker border on hover.
TextField {
    id: fld
    hoverEnabled: true
    implicitHeight: 34
    font.pixelSize: 13
    color: Geist.ink
    placeholderTextColor: Geist.inkTertiary
    selectedTextColor: "#ffffff"
    selectionColor: Geist.accent
    background: Rectangle {
        radius: 6
        color: fld.enabled ? "#ffffff" : Geist.pageBg
        border.width: 1
        border.color: fld.activeFocus ? Geist.accent : (fld.hovered ? Geist.lineHover : Geist.line)
    }
}
