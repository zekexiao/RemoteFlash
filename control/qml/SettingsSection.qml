import QtQuick
import QtQuick.Layouts
import remoteflashmain

// Reusable grouped settings card: header, hairline and a body column. The
// page composes one of these per concern (share / connect / account / logs).
Rectangle {
    id: section

    property string title: ""
    property string subtitle: ""

    default property alias content: body.data

    implicitHeight: layout.implicitHeight + 1
    radius: 10
    color: "#ffffff"
    border.color: Geist.line

    ColumnLayout {
        id: layout
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: 18
            Layout.topMargin: 13
            Layout.bottomMargin: 10
            spacing: 2

            Text {
                text: section.title
                color: Geist.ink
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }

            Text {
                text: section.subtitle
                color: Geist.inkTertiary
                font.pixelSize: 11
                visible: text.length > 0
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height: 1
            color: Geist.line
        }

        ColumnLayout {
            id: body
            Layout.fillWidth: true
            spacing: 0
        }
    }
}
