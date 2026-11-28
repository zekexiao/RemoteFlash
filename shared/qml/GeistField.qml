import QtQuick
import QtQuick.Controls

// Geist-style single-line input: white with a hairline border, accent-colored
// focus ring, darker border on hover. The hint is a hand-rolled overlay:
// the Material style's placeholderText floats upward on focus, an animation
// that needs headroom this compact 34px field does not have - so the style
// placeholder stays empty and ours just hides once text is entered.
TextField {
    id: fld
    property string hint
    hoverEnabled: true
    implicitHeight: 34
    font.pixelSize: 13
    color: Geist.ink
    placeholderText: ""
    selectedTextColor: "#ffffff"
    selectionColor: Geist.accent
    background: Rectangle {
        radius: 6
        color: fld.enabled ? "#ffffff" : Geist.pageBg
        border.width: 1
        border.color: fld.activeFocus ? Geist.accent : (fld.hovered ? Geist.lineHover : Geist.line)
    }

    Text {
        text: fld.hint
        visible: fld.hint.length > 0 && fld.text.length === 0
        color: Geist.inkTertiary
        font: fld.font
        verticalAlignment: Text.AlignVCenter
        anchors.left: parent.left
        anchors.leftMargin: fld.leftPadding
        anchors.verticalCenter: parent.verticalCenter
    }
}
