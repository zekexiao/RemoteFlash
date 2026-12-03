import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Add/rename dialog for a device group.
Dialog {
    id: dialog

    required property var model  // DeviceModel

    property string mode: "add"
    property string originalName: ""

    anchors.centerIn: parent
    width: 300
    padding: 18
    modal: true
    title: mode === "add" ? "新分组" : "重命名分组"

    function openForAdd() {
        mode = "add";
        originalName = "";
        groupNameField.text = "";
        groupNameField.forceActiveFocus();
        open();
    }

    function openForRename(name) {
        mode = "rename";
        originalName = name;
        groupNameField.text = name;
        groupNameField.forceActiveFocus();
        open();
    }

    background: Rectangle {
        color: "#ffffff"
        radius: 12
        border.color: Geist.line
    }
    header: Text {
        text: dialog.title
        color: Geist.ink
        font.pixelSize: 14
        font.weight: Font.DemiBold
        padding: 18
        bottomPadding: 0
    }

    contentItem: ColumnLayout {
        spacing: 12

        GeistField {
            id: groupNameField
            Layout.fillWidth: true
            hint: "分组名称"
            selectByMouse: true
        }

        RowLayout {
            Layout.fillWidth: true

            Item { Layout.fillWidth: true }

            GeistButton {
                text: "取消"
                implicitWidth: 86
                implicitHeight: 34
                font.pixelSize: 13
                onClicked: dialog.close()
            }

            GeistButton {
                text: "保存"
                primary: true
                implicitWidth: 86
                implicitHeight: 34
                font.pixelSize: 13
                enabled: groupNameField.text.trim().length > 0
                onClicked: {
                    if (dialog.mode === "add")
                        dialog.model.addGroup(groupNameField.text);
                    else
                        dialog.model.renameGroup(dialog.originalName, groupNameField.text);
                    dialog.close();
                }
            }
        }
    }
}
