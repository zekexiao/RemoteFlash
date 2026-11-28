import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Control-center sidebar: navigation entries, the list of active session
// processes and the relay reachability status at the bottom.
Rectangle {
    id: sidebar

    property string page: "home"
    required property var sessions  // SessionLauncher (ListModel + raise/closeAt)
    required property var probe     // RelayProbe

    signal navigate(string page)

    width: 128
    anchors.left: parent.left
    anchors.top: parent.top
    anchors.bottom: parent.bottom
    color: "#ffffff"

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 4

        Text {
            text: "remoteflash"
            color: Geist.ink
            font.pixelSize: 15
            font.weight: Font.DemiBold
            Layout.bottomMargin: 10
        }

        NavItem {
            Layout.fillWidth: true
            text: "主页"
            active: sidebar.page === "home"
            onClicked: sidebar.navigate("home")
        }

        NavItem {
            Layout.fillWidth: true
            text: "历史"
            active: sidebar.page === "history"
            onClicked: sidebar.navigate("history")
        }

        NavItem {
            Layout.fillWidth: true
            text: "设置"
            active: sidebar.page === "settings"
            onClicked: sidebar.navigate("settings")
        }

        Text {
            Layout.topMargin: 10
            text: "会话"
            color: Geist.inkTertiary
            font.pixelSize: 10
            visible: sidebar.sessions.count > 0
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: 2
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
                color: sessionMouse.containsMouse ? "#f0f0f0" : "transparent"

                MouseArea {
                    id: sessionMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: sidebar.sessions.raise(index)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 4
                    spacing: 4

                    StatusDot {
                        dotColor: Geist.success
                        width: 5
                        height: 5
                        radius: 2.5
                    }

                    Text {
                        Layout.fillWidth: true
                        text: target
                        color: Geist.ink
                        font.pixelSize: 12
                        font.family: "Consolas"
                        elide: Text.ElideRight
                    }

                    Text {
                        text: "×"
                        color: Geist.inkTertiary
                        font.pixelSize: 13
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
            spacing: 6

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
                color: sidebar.probe.state === 2 ? Geist.successText : Geist.inkSecondary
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
