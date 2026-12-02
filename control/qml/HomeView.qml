import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Home page: the share-this-machine card and the connect-to-remote card, side
// by side. Layout follows the design mockup: credentials are the share card's
// heroes (large mono numerals with icon-button actions), the connect card
// carries the recent-history quick list inline.
Item {
    id: view

    required property var backend      // HostProcess
    required property var settings     // persisted Settings object
    required property var history      // HistoryModel
    property string clipboardText: ""  // bound by the shell's copy helper
    property string initialTarget: ""
    property string initialPassword: ""
    property bool passwordHidden: false

    signal connectRequested(string target, string password)
    signal copyRequested(string text)
    // "Add to device management" from a recent-connection row: the connection
    // is already recorded by the session; this marks it as a saved device.
    signal manageRequested(string target, bool isId)

    // The shell owns the "ID needs a relay" validation; it reports back here.
    function showConnectError(message) {
        clientError.text = message;
    }

    Row {
        anchors.fill: parent
        anchors.margins: 22
        anchors.leftMargin: 22 + 190
        spacing: 18

        // ---- Share card ----
        Rectangle {
            id: shareCard
            // Manual proportional sizing: Qt Quick Layouts treat implicit
            // widths as minimums, and the credential rows' large mono text
            // makes the share card's implicit width large enough to push the
            // connect card out of the window. Width bindings are exact.
            width: Math.floor((parent.width - parent.spacing) * 0.55)
            height: parent.height
            radius: 10
            color: "#ffffff"
            border.color: Geist.line

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                anchors.leftMargin: 22
                anchors.rightMargin: 22
                spacing: 0

                RowLayout {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 16

                    Text {
                        text: "共享本机"
                        color: Geist.ink
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }

                    Item { Layout.fillWidth: true }

                    Rectangle {
                        radius: 999
                        color: view.backend.running ? Geist.successBg : "#f5f5f5"
                        border.color: view.backend.running ? Geist.successLine : Geist.line
                        implicitWidth: statusRow.implicitWidth + 16
                        implicitHeight: 20

                        RowLayout {
                            id: statusRow
                            anchors.centerIn: parent
                            spacing: 5

                            StatusDot { dotColor: view.backend.running ? Geist.success : Geist.inkTertiary }

                            Text {
                                text: view.backend.running ? "共享中" : "未共享"
                                color: view.backend.running ? Geist.successText : Geist.inkSecondary
                                font.pixelSize: 11
                            }
                        }
                    }
                }

                // Toggle row, separated from the credentials by a hairline.
                RowLayout {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 14
                    spacing: 10

                    ColumnLayout {
                        spacing: 1

                        Text {
                            text: "允许远控"
                            color: Geist.ink
                            font.pixelSize: 13
                        }

                        Text {
                            text: view.backend.serviceMode ? "服务模式：退出控制中心会停止共享" : "关闭后拒绝一切新连接"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }
                    }

                    Item { Layout.fillWidth: true }

                    Switch {
                        id: allowSwitch
                        padding: 0
                        implicitHeight: 38
                        Component.onCompleted: checked = view.settings.savedAllowRemote
                        onCheckedChanged: {
                            if (checked === view.settings.savedAllowRemote)
                                return;
                            if (checked) {
                                if (!view.backend.available) {
                                    shareError.text = "未找到 remoteflash_host.exe，请把它与界面程序放在同一目录。";
                                    checked = false;
                                    return;
                                }
                                shareError.text = "";
                                view.settings.savedAllowRemote = true;
                                view.backend.start(view.settings.savedHostPort, view.settings.savedFps, view.settings.savedBitrate,
                                                   view.settings.savedCodecIndex === 0 ? "hevc" : "h264",
                                                   view.settings.chromaName(),
                                                   view.settings.savedMonitor, view.settings.savedAdaptive, view.settings.permanentPassword(),
                                                   view.settings.savedRelay, view.settings.relayKey(), view.settings.savedForceRelay,
                                                   view.settings.savedTempPasswordMode);
                            } else {
                                view.settings.savedAllowRemote = false;
                                view.backend.stop();
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 16
                    height: 1
                    color: Geist.line
                }

                // Credentials render unconditionally: the host persists its
                // temporary password across restarts, so the cached copies in
                // settings stay accurate while the backend is off.
                Text {
                    text: "设备 ID"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                    Layout.bottomMargin: 4
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 14
                    spacing: 4

                    Text {
                        readonly property string raw: view.backend.deviceId.length > 0 ? view.backend.deviceId : view.settings.savedDeviceId
                        text: raw.length === 9 ? raw.slice(0, 3) + " " + raw.slice(3, 6) + " " + raw.slice(6) : (raw.length > 0 ? raw : "—")
                        color: Geist.ink
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        font.family: "Consolas"
                        font.letterSpacing: 3
                    }

                    IconButton {
                        iconSource: "icons/icon-copy.svg"
                        visible: (view.backend.deviceId.length > 0 ? view.backend.deviceId : view.settings.savedDeviceId).length > 0
                        onClicked: view.copyRequested(view.backend.deviceId.length > 0 ? view.backend.deviceId : view.settings.savedDeviceId)
                    }

                    Item { Layout.fillWidth: true }
                }

                Text {
                    text: "临时密码"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                    Layout.bottomMargin: 4
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    Text {
                        readonly property string raw: view.backend.password.length > 0 ? view.backend.password : view.settings.tempPassword()
                        readonly property string grouped: raw.length === 6 ? raw.slice(0, 3) + " " + raw.slice(3) : raw
                        text: raw.length === 0 ? "—" : (passwordHidden ? "••• •••" : grouped)
                        color: Geist.ink
                        font.pixelSize: 21
                        font.weight: Font.Bold
                        font.family: "Consolas"
                        font.letterSpacing: 4
                    }

                    IconButton {
                        iconSource: "icons/icon-copy.svg"
                        visible: (view.backend.password.length > 0 ? view.backend.password : view.settings.tempPassword()).length > 0
                        onClicked: view.copyRequested(view.backend.password.length > 0 ? view.backend.password : view.settings.tempPassword())
                    }

                    IconButton {
                        iconSource: passwordHidden ? "icons/icon-eye-off.svg" : "icons/icon-eye.svg"
                        visible: (view.backend.password.length > 0 ? view.backend.password : view.settings.tempPassword()).length > 0
                        onClicked: passwordHidden = !passwordHidden
                    }

                    IconButton {
                        // Burns the current temporary password immediately:
                        // the host rotates and prints the new one.
                        iconSource: "icons/icon-refresh.svg"
                        enabled: view.backend.running
                        opacity: enabled ? 1.0 : 0.4
                        onClicked: view.backend.rotatePassword()
                    }

                    Item { Layout.fillWidth: true }
                }

                Text {
                    id: shareError
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    color: Geist.danger
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                }

                Item { Layout.fillHeight: true }
            }
        }

        // ---- Connect card ----
        Rectangle {
            width: parent.width - parent.spacing - shareCard.width
            height: parent.height
            radius: 10
            color: "#ffffff"
            border.color: Geist.line

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                anchors.leftMargin: 22
                anchors.rightMargin: 22
                spacing: 6

                Text {
                    text: "远程控制"
                    color: Geist.ink
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    Layout.bottomMargin: 10
                }

                FieldLabel { text: "设备 ID 或 IP 地址" }
                GeistField {
                    id: addressField
                    Layout.fillWidth: true
                    hint: "482 916 305 或 192.168.1.23"
                    font.family: "Consolas"
                    selectByMouse: true
                    text: view.initialTarget
                }

                Item { height: 4 }

                FieldLabel { text: "密码" }
                GeistField {
                    id: clientPasswordField
                    Layout.fillWidth: true
                    hint: "临时或长期密码"
                    font.family: "Consolas"
                    maximumLength: 32
                    selectByMouse: true
                    text: view.initialPassword
                }

                Item { height: 6 }

                GeistButton {
                    Layout.fillWidth: true
                    implicitHeight: 42
                    text: "连接"
                    primary: true
                    font.pixelSize: 15
                    enabled: addressField.text.trim().length > 0 && clientPasswordField.text.length >= 4
                    onClicked: {
                        clientError.text = "";
                        view.connectRequested(addressField.text.trim(), clientPasswordField.text);
                    }
                }

                Text {
                    id: clientError
                    Layout.fillWidth: true
                    color: Geist.danger
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.topMargin: 10
                    height: 1
                    color: Geist.line
                    visible: view.history.count > 0
                }

                Text {
                    Layout.topMargin: 8
                    text: "最近连接"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                    visible: view.history.count > 0
                }

                ListView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.topMargin: 2
                    clip: true
                    spacing: 1
                    visible: view.history.count > 0
                    model: view.history

                    delegate: Rectangle {
                        required property string target
                        required property string password
                        required property string time
                        required property bool isId
                        required property bool managed

                        width: ListView.view.width
                        height: 32
                        radius: 7
                        color: recentMouse.containsMouse ? "#f5f5f5" : "transparent"

                        // HoverHandler stays hovered over the child button,
                        // unlike a MouseArea under another hover-accepting item.
                        HoverHandler { id: rowHover }

                        MouseArea {
                            id: recentMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                addressField.text = target;
                                clientPasswordField.text = password;
                            }
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 8

                            Text {
                                text: target
                                color: Geist.inkSecondary
                                font.pixelSize: 12
                                font.family: "Consolas"
                                elide: Text.ElideRight
                            }

                            Item { Layout.fillWidth: true }

                            // The timestamp and the save action share one slot:
                            // hovering swaps the time for "添加" so the row
                            // does not need extra width. "已添加" confirms that
                            // the connection is already a managed device.
                            Item {
                                Layout.preferredWidth: 96
                                Layout.fillHeight: true

                                Text {
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: time
                                    color: Geist.inkTertiary
                                    font.pixelSize: 11
                                    opacity: rowHover.hovered ? 0 : 1
                                }

                                GeistButton {
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    implicitWidth: 52
                                    implicitHeight: 26
                                    text: "添加"
                                    font.pixelSize: 12
                                    visible: rowHover.hovered && !managed
                                    onClicked: view.manageRequested(target, isId)
                                }

                                Text {
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: "已添加"
                                    color: Geist.inkTertiary
                                    font.pixelSize: 10
                                    visible: rowHover.hovered && managed
                                }
                            }
                        }
                    }
                }

                Item { Layout.fillHeight: true; visible: view.history.count === 0 }
            }
        }
    }
}
