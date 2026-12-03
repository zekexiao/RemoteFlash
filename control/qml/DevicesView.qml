import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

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
    signal copyRequested(string text)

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
                            const pos = mapToItem(view, x, y);
                            groupMenu.openAt(modelData, pos.x, pos.y);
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
                    onClicked: nameDialog.openForAdd()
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
                                confirmDelete.openAt(key, pos.x, pos.y);
                            }
                            onCopyRequested: function(text) { view.copyRequested(text); }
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

    GroupMenu {
        id: groupMenu
        onRenameRequested: function(name) { nameDialog.openForRename(name); }
        onDeleteRequested: function(name) {
            if (view.activeGroup === name)
                view.activeGroup = "";
            view.model.removeGroup(name);
        }
    }

    DeviceDeletePopup {
        id: confirmDelete
        onConfirmed: function(key) { view.model.removeDevice(key); }
    }

    GroupNameDialog {
        id: nameDialog
        model: view.model
    }

    DeviceEditDialog {
        id: editDialog
        model: view.model
    }
}
