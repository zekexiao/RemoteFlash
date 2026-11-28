import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One settings row: fixed-width label on the left (with optional secondary
// subtitle line), the control on the right, a hairline separator below.
// Height is driven by the control; rows read as a two-column table.
ColumnLayout {
    id: row

    property string label: ""
    property string labelSub: ""
    property bool last: false
    default property alias content: controlArea.data

    spacing: 0

    RowLayout {
        Layout.fillWidth: true
        Layout.margins: 18
        Layout.topMargin: 9
        Layout.bottomMargin: 9
        spacing: 16

        ColumnLayout {
            Layout.preferredWidth: 112
            Layout.alignment: Qt.AlignVCenter
            spacing: 1

            Text {
                text: row.label
                color: Geist.ink
                font.pixelSize: 12
                font.weight: Font.Medium
            }

            Text {
                text: row.labelSub
                color: Geist.inkTertiary
                font.pixelSize: 10
                visible: row.labelSub.length > 0
            }
        }

        ColumnLayout {
            id: controlArea
            Layout.fillWidth: true
            spacing: 3
        }
    }

    Rectangle {
        Layout.fillWidth: true
        height: row.last ? 0 : 1
        color: Geist.line
        visible: !row.last
    }
}
