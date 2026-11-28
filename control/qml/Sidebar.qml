import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Control-center sidebar: navigation entries with icons, the list of active
// session processes and the relay reachability status at the bottom.
Rectangle {
    id: sidebar

    property string page: "home"
    required property var sessions  // SessionLauncher (ListModel + raise/closeAt)
    required property var probe     // RelayProbe

    signal navigate(string page)

    width: 190
    anchors.left: parent.left
    anchors.top: parent.top
    anchors.bottom: parent.bottom
    color: "#ffffff"

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: 14
        anchors.bottomMargin: 10
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        spacing: 2

        NavItem {
            Layout.fillWidth: true
            text: "主页"
            iconSource: Qt.resolvedUrl("icons/nav-home.svg")
            active: sidebar.page === "home"
            onClicked: sidebar.navigate("home")
        }

        NavItem {
            Layout.fillWidth: true
            text: "历史"
            iconSource: Qt.resolvedUrl("icons/nav-history.svg")
            active: sidebar.page === "history"
            onClicked: sidebar.navigate("history")
        }

        NavItem {
            Layout.fillWidth: true
            text: "设置"
            iconSource: Qt.resolvedUrl("icons/nav-settings.svg")
            active: sidebar.page === "settings"
            onClicked: sidebar.navigate("settings")
        }

        Text {
            Layout.topMargin: 20
            Layout.leftMargin: 10
            Layout.bottomMargin: 4
            text: "活跃会话"
            color: Geist.inkTertiary
            font.pixelSize: 10
            font.weight: Font.DemiBold
            visible: sidebar.sessions.count > 0
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 2
            visible: sidebar.sessions.count > 0
            model: sidebar.sessions

            delegate: Rectangle {
                required property string target
                required property int index

                width: ListView.view.width
                height: 28
                radius: 6
                color: sessionMouse.containsMouse ? "#f7f7f7" : "transparent"

                MouseArea {
                    id: sessionMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: sidebar.sessions.raise(index)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 6
                    spacing: 7

                    StatusDot {
                        dotColor: Geist.success
                        width: 6
                        height: 6
                        radius: 3
                    }

                    Text {
                        Layout.fillWidth: true
                        text: target
                        color: Geist.inkSecondary
                        font.pixelSize: 12
                        font.family: "Consolas"
                        elide: Text.ElideRight
                    }

                    Text {
                        text: "✕"
                        color: Geist.inkTertiary
                        font.pixelSize: 11
                        visible: sessionMouse.containsMouse

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: function(mouse) {
                                mouse.accepted = true;
                                sidebar.sessions.closeAt(index);
                            }
                        }
                    }
                }
            }
        }

        Item { Layout.fillHeight: true; visible: sidebar.sessions.count === 0 }

        Rectangle {
            Layout.fillWidth: true
            height: 1
            color: Geist.line
            Layout.bottomMargin: 8
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 10
            spacing: 7

            StatusDot {
                dotColor: sidebar.probe.state === 2 ? Geist.success
                        : sidebar.probe.state === 1 ? Geist.warning
                        : sidebar.probe.state === 3 ? Geist.danger : Geist.inkTertiary
            }

            Text {
                Layout.fillWidth: true
                text: sidebar.probe.state === 2 ? "中继已连接"
                    : sidebar.probe.state === 1 ? "正在连接中继"
                    : sidebar.probe.state === 3 ? "中继不可达"
                    : "未配置中继"
                color: sidebar.probe.state === 2 ? Geist.successText : Geist.inkTertiary
                font.pixelSize: 11
                elide: Text.ElideRight
            }
        }
    }

    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Geist.line
    }
}
