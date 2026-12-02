import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Devices page: managed devices only. A device becomes managed when the user
// adds it (dialog or the recent list's add action); ad-hoc connections stay
// in the recent list and never appear here as ungrouped entries. Each managed
// device has an editable name, one group, a saved password, a note and the
// list of connection timestamps. Rows expand inline to the detail; the hover
// connect button is the quick path. Groups are filtered through the chip row;
// user groups carry a right-click menu (rename/delete), deletion falls
// devices back to ungrouped.
Item {
    id: view

    required property var model  // DeviceModel

    signal connectRequested(string target, string password)

    property string activeGroup: ""   // "" = all, "\u0000ungrouped" = ungrouped sentinel
    property string searchText: ""
    property string expandedKey: ""

    function matchesGroup(group) {
        if (view.activeGroup === "")
            return true;
        if (view.activeGroup === "\u0000ungrouped")
            return group.length === 0 || view.model.groups.indexOf(group) < 0;
        return group === view.activeGroup;
    }

    // Rows are filtered in place (hidden rows collapse to zero height), so the
    // divider between rows and the list container need the visible count
    // rather than the model's raw count.
    function rowMatches(d) {
        if (!d || !d.managed)
            return false;
        if (!view.matchesGroup(d.group || ""))
            return false;
        if (view.searchText.length === 0)
            return true;
        return (d.name || "").toLowerCase().includes(view.searchText)
                || (d.target || "").toLowerCase().includes(view.searchText);
    }

    readonly property int shownCount: {
        view.model.revision;
        let n = 0;
        for (let i = 0; i < view.model.count; ++i) {
            if (view.rowMatches(view.model.device(i)))
                ++n;
        }
        return n;
    }

    function shownAfter(index) {
        view.model.revision;
        for (let i = index + 1; i < view.model.count; ++i) {
            if (view.rowMatches(view.model.device(i)))
                return true;
        }
        return false;
    }

    Flickable {
        anchors.fill: parent
        anchors.leftMargin: 190
        contentWidth: width
        contentHeight: column.implicitHeight + 44
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: column
            x: 22
            y: 22
            width: parent ? parent.width - 44 : 600
            spacing: 12

            // ---- head ----
            RowLayout {
                Layout.fillWidth: true

                Text {
                    text: "设备"
                    color: Geist.ink
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                }

                Text {
                    text: view.model.managedCount + " 台"
                    color: Geist.inkTertiary
                    font.pixelSize: 12
                }

                Item { Layout.fillWidth: true }

                GeistButton {
                    text: "+ 添加设备"
                    primary: true
                    implicitHeight: 42
                    implicitWidth: 140
                    font.pixelSize: 15
                    onClicked: editDialog.openForAdd()
                }
            }

            // ---- search ----
            GeistField {
                Layout.fillWidth: true
                hint: "搜索名称或地址"
                implicitHeight: 38
                onTextChanged: view.searchText = text.trim().toLowerCase()
            }

            // ---- group chips ----
            Flow {
                Layout.fillWidth: true
                spacing: 6

                GroupChip {
                    label: "全部"
                    count: view.model.managedCount
                    active: view.activeGroup === ""
                    onClicked: view.activeGroup = ""
                }

                Repeater {
                    model: view.model.groups

                    GroupChip {
                        required property string modelData
                        label: modelData
                        count: { view.model.revision; return view.model.groupCount(modelData) }
                        active: view.activeGroup === modelData
                        custom: true
                        onClicked: view.activeGroup = modelData
                        onMenuRequested: function(x, y) {
                            groupMenu.targetGroup = modelData;
                            const pos = mapToItem(view, x, y);
                            groupMenu.x = pos.x;
                            groupMenu.y = pos.y;
                            groupMenu.open();
                        }
                    }
                }

                GroupChip {
                    label: "未分组"
                    count: { view.model.revision; return view.model.ungroupedCount() }
                    active: view.activeGroup === "\u0000ungrouped"
                    visible: { view.model.revision; return view.model.ungroupedCount() > 0 || view.activeGroup === "\u0000ungrouped" }
                    onClicked: view.activeGroup = "\u0000ungrouped"
                }

                GroupChip {
                    label: "+ 新分组"
                    ghost: true
                    count: -1
                    onClicked: {
                        nameDialog.mode = "add";
                        nameDialog.originalName = "";
                        nameDialog.open();
                    }
                }
            }

            // ---- device list ----
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: listColumn.implicitHeight + 2
                radius: 10
                color: "#ffffff"
                border.color: Geist.line
                visible: view.shownCount > 0

                Column {
                    id: listColumn
                    width: parent.width - 2
                    x: 1
                    y: 1

                    Repeater {
                        model: view.model

                        delegate: DeviceRow {
                            width: listColumn.width
                            visible: managed && view.matchesGroup(group)
                                     && (view.searchText.length === 0
                                         || name.toLowerCase().includes(view.searchText)
                                         || target.toLowerCase().includes(view.searchText))
                            height: visible ? implicitHeight : 0
                            expanded: view.expandedKey === key
                            clip: true
                            showDivider: view.shownAfter(index)

                            onToggleExpand: view.expandedKey = expanded ? "" : key
                            onConnectRequested: function(target, password) { view.connectRequested(target, password); }
                            onEditRequested: editDialog.openForEdit(key, rawName, target, isId, password, group, note)
                            onDeleteRequested: function(x, y) {
                                const pos = mapToItem(view, x, y);
                                confirmDelete.targetKey = key;
                                confirmDelete.x = Math.max(8, Math.min(pos.x - confirmDelete.width / 2,
                                                                       view.width - confirmDelete.width - 12));
                                confirmDelete.y = pos.y + 6;
                                confirmDelete.open();
                            }
                            onCopyRequested: function(text) { copyHelper.copyText(text); }
                        }
                    }
                }
            }

            // empty states: no managed devices at all vs. filter matched nothing
            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: 40
                visible: view.model.managedCount === 0
                spacing: 4

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: "还没有添加设备"
                    color: Geist.inkSecondary
                    font.pixelSize: 13
                }

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: "在主页的「最近连接」里点「添加」，或用右上角的「添加设备」"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: 40
                visible: view.model.managedCount > 0 && view.shownCount === 0
                spacing: 4

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: "没有匹配的设备"
                    color: Geist.inkSecondary
                    font.pixelSize: 13
                }

                Text {
                    Layout.alignment: Qt.AlignHCenter
                    text: "换个关键词或分组试试"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                }
            }

            Item { height: 4 }
        }
    }

    TextEdit {
        id: copyHelper
        visible: false
        function copyText(text) {
            copyHelper.text = text;
            copyHelper.selectAll();
            copyHelper.copy();
            copyHelper.select(0, 0);
        }
    }

    // ---- delete confirmation popup (opens next to the cursor) ----
    Popup {
        id: confirmDelete
        property string targetKey: ""
        padding: 10
        width: 196
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        background: Rectangle {
            color: "#ffffff"
            radius: 8
            border.color: Geist.line
        }

        contentItem: Column {
            spacing: 10

            Text {
                text: "删除该设备？"
                color: Geist.ink
                font.pixelSize: 12
            }

            Row {
                spacing: 8
                anchors.right: parent.right

                GeistButton {
                    text: "取消"
                    implicitHeight: 34
                    implicitWidth: 66
                    font.pixelSize: 13
                    onClicked: confirmDelete.close()
                }

                GeistButton {
                    text: "删除"
                    primary: true
                    implicitHeight: 34
                    implicitWidth: 66
                    font.pixelSize: 13
                    onClicked: {
                        view.model.removeDevice(confirmDelete.targetKey);
                        confirmDelete.close();
                    }
                }
            }
        }
    }

    // ---- group context menu ----
    Popup {
        id: groupMenu
        property string targetGroup: ""
        padding: 4
        width: 132

        background: Rectangle {
            color: "#ffffff"
            radius: 8
            border.color: Geist.line
        }

        Column {
            spacing: 0

            MenuItem {
                text: "重命名分组"
                font.pixelSize: 13
                width: groupMenu.width - 8
                height: 36
                onTriggered: {
                    nameDialog.mode = "rename";
                    nameDialog.originalName = groupMenu.targetGroup;
                    nameDialog.open();
                }
            }

            MenuItem {
                text: "删除分组"
                font.pixelSize: 13
                width: groupMenu.width - 8
                height: 36
                contentItem: Text {
                    text: parent.text
                    color: Geist.danger
                    font: parent.font
                    verticalAlignment: Text.AlignVCenter
                }
                onTriggered: {
                    if (view.activeGroup === groupMenu.targetGroup)
                        view.activeGroup = "";
                    view.model.removeGroup(groupMenu.targetGroup);
                }
            }
        }
    }

    // ---- group name dialog (add / rename) ----
    Dialog {
        id: nameDialog
        property string mode: "add"
        property string originalName: ""
        anchors.centerIn: parent
        width: 300
        padding: 18
        modal: true
        title: mode === "add" ? "新分组" : "重命名分组"

        background: Rectangle {
            color: "#ffffff"
            radius: 12
            border.color: Geist.line
        }
        header: Text {
            text: nameDialog.title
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
                text: nameDialog.originalName
            }

            RowLayout {
                Layout.fillWidth: true

                Item { Layout.fillWidth: true }

                GeistButton {
                    text: "取消"
                    implicitWidth: 86
                    implicitHeight: 34
                    font.pixelSize: 13
                    onClicked: nameDialog.close()
                }

                GeistButton {
                    text: "保存"
                    primary: true
                    implicitWidth: 86
                    implicitHeight: 34
                    font.pixelSize: 13
                    enabled: groupNameField.text.trim().length > 0
                    onClicked: {
                        if (nameDialog.mode === "add")
                            view.model.addGroup(groupNameField.text);
                        else
                            view.model.renameGroup(nameDialog.originalName, groupNameField.text);
                        nameDialog.close();
                    }
                }
            }
        }
    }

    // ---- device add/edit dialog ----
    Dialog {
        id: editDialog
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
            dlgGroup.currentIndex = Math.max(0, groupModel().indexOf(group) + 1);
            open();
        }

        function groupModel() {
            return view.model.groups;
        }

        background: Rectangle {
            color: "#ffffff"
            radius: 12
            border.color: Geist.line
        }
        header: Text {
            text: editDialog.mode === "add" ? "添加设备" : "编辑设备"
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
                // The target is the device's identity key; it is fixed once
                // the device exists. Changing machines means a new device.
                readOnly: editDialog.mode === "edit"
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
                model: ["未分组"].concat(view.model.groups)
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
                    onClicked: editDialog.close()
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
                        const group = dlgGroup.currentIndex <= 0 ? "" : view.model.groups[dlgGroup.currentIndex - 1];
                        if (editDialog.mode === "add") {
                            view.model.addDevice(dlgName.text.trim(), target, isId,
                                                 dlgPassword.text, group, dlgNote.text.trim());
                        } else {
                            view.model.updateDevice(editDialog.editKey, dlgName.text.trim(),
                                                    dlgPassword.text, group, dlgNote.text.trim());
                        }
                        editDialog.close();
                    }
                }
            }
        }
    }
}
