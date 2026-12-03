import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Add/edit dialog for a managed device. The target is the identity key and is
// read-only once the device exists; changing machines means a new device.
Dialog {
    id: dialog

    required property var model  // DeviceModel

    property string mode: "add"
    property string editKey: ""

    anchors.centerIn: parent
    width: 380
    padding: 20
    modal: true

    function openForAdd() {
        mode = "add";
        editKey = "";
        dlgName.text = "";
        dlgTarget.text = "";
        dlgPassword.text = "";
        dlgNote.text = "";
        dlgGroup.currentIndex = 0;
        dlgName.forceActiveFocus();
        open();
    }

    function openForEdit(key, name, target, isId, password, group, note) {
        mode = "edit";
        editKey = key;
        dlgName.text = name;
        dlgTarget.text = target;
        dlgPassword.text = password;
        dlgNote.text = note;
        dlgGroup.currentIndex = Math.max(0, model.groups.indexOf(group) + 1);
        open();
    }

    background: Rectangle {
        color: "#ffffff"
        radius: 12
        border.color: Geist.line
    }
    header: Text {
        text: dialog.mode === "add" ? "添加设备" : "编辑设备"
        color: Geist.ink
        font.pixelSize: 14
        font.weight: Font.DemiBold
        padding: 20
        bottomPadding: 0
    }

    contentItem: ColumnLayout {
        spacing: 4

        FieldLabel { text: "名称" }
        GeistField {
            id: dlgName
            Layout.fillWidth: true
            hint: "可选，默认使用地址"
            selectByMouse: true
        }

        Item { height: 4 }
        FieldLabel { text: "设备 ID 或 IP 地址" }
        GeistField {
            id: dlgTarget
            Layout.fillWidth: true
            hint: "482 916 305 或 192.168.1.23"
            font.family: "Consolas"
            selectByMouse: true
            readOnly: dialog.mode === "edit"
            opacity: readOnly ? 0.6 : 1.0
        }

        Item { height: 4 }
        FieldLabel { text: "密码" }
        GeistField {
            id: dlgPassword
            Layout.fillWidth: true
            hint: "留空则每次连接时输入"
            font.family: "Consolas"
            maximumLength: 32
            selectByMouse: true
        }

        Item { height: 4 }
        FieldLabel { text: "分组" }
        GeistComboBox {
            id: dlgGroup
            Layout.fillWidth: true
            implicitHeight: 34
            font.pixelSize: 13
            model: ["未分组"].concat(dialog.model.groups)
        }

        Item { height: 4 }
        FieldLabel { text: "备注" }
        GeistField {
            id: dlgNote
            Layout.fillWidth: true
            hint: "可选"
            selectByMouse: true
        }

        Item { height: 8 }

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
                enabled: dlgTarget.text.trim().length > 0
                onClicked: {
                    const rawTarget = dlgTarget.text.trim();
                    const compact = rawTarget.replace(/\s+/g, "");
                    const isId = /^\d{9}$/.test(compact);
                    const target = isId ? compact : rawTarget;
                    const group = dlgGroup.currentIndex <= 0 ? "" : dialog.model.groups[dlgGroup.currentIndex - 1];
                    if (dialog.mode === "add") {
                        dialog.model.addDevice(dlgName.text.trim(), target, isId,
                                               dlgPassword.text, group, dlgNote.text.trim());
                    } else {
                        dialog.model.updateDevice(dialog.editKey, dlgName.text.trim(),
                                                  dlgPassword.text, group, dlgNote.text.trim());
                    }
                    dialog.close();
                }
            }
        }
    }
}
