import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Share card: the allow-remote toggle plus the host's device ID and temporary
// password with their copy/reveal/rotate actions.
Rectangle {
    id: card

    required property var backend      // HostProcess
    required property var settings     // persisted Settings object

    signal copyRequested(string text)

    readonly property string displayedDeviceId: backend.deviceId.length > 0 ? backend.deviceId : settings.savedDeviceId
    readonly property string displayedPassword: backend.password.length > 0 ? backend.password : settings.tempPassword()

    property bool passwordHidden: false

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
                color: card.backend.running ? Geist.successBg : "#f5f5f5"
                border.color: card.backend.running ? Geist.successLine : Geist.line
                implicitWidth: statusRow.implicitWidth + 16
                implicitHeight: 20

                RowLayout {
                    id: statusRow
                    anchors.centerIn: parent
                    spacing: 5

                    StatusDot { dotColor: card.backend.running ? Geist.success : Geist.inkTertiary }

                    Text {
                        text: card.backend.running ? "共享中" : "未共享"
                        color: card.backend.running ? Geist.successText : Geist.inkSecondary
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
                    text: card.backend.serviceMode ? "服务模式：退出控制中心会停止共享" : "关闭后拒绝一切新连接"
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                }
            }

            Item { Layout.fillWidth: true }

            Switch {
                id: allowSwitch
                padding: 0
                implicitHeight: 38
                Component.onCompleted: checked = card.settings.savedAllowRemote
                onCheckedChanged: {
                    if (checked === card.settings.savedAllowRemote)
                        return;
                    if (checked) {
                        if (!card.backend.available) {
                            shareError.text = "未找到 remoteflash_host.exe，请把它与界面程序放在同一目录。";
                            checked = false;
                            return;
                        }
                        shareError.text = "";
                        card.settings.savedAllowRemote = true;
                        card.backend.start(card.settings.savedHostPort, card.settings.savedFps,
                                           card.settings.savedBitrate,
                                           card.settings.savedCodecIndex === 0 ? "hevc" : "h264",
                                           card.settings.chromaName(),
                                           card.settings.savedMonitor, card.settings.savedAdaptive,
                                           card.settings.permanentPassword(),
                                           card.settings.savedRelay, card.settings.relayKey(),
                                           card.settings.savedForceRelay, card.settings.savedTempPasswordMode);
                    } else {
                        card.settings.savedAllowRemote = false;
                        card.backend.stop();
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
                readonly property string raw: card.displayedDeviceId
                text: raw.length === 9 ? raw.slice(0, 3) + " " + raw.slice(3, 6) + " " + raw.slice(6) : (raw.length > 0 ? raw : "—")
                color: Geist.ink
                font.pixelSize: 21
                font.weight: Font.Bold
                font.family: "Consolas"
                font.letterSpacing: 3
            }

            IconButton {
                iconSource: "icons/icon-copy.svg"
                visible: card.displayedDeviceId.length > 0
                onClicked: card.copyRequested(card.displayedDeviceId)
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
                readonly property string raw: card.displayedPassword
                readonly property string grouped: raw.length === 6 ? raw.slice(0, 3) + " " + raw.slice(3) : raw
                text: raw.length === 0 ? "—" : (card.passwordHidden ? "••• •••" : grouped)
                color: Geist.ink
                font.pixelSize: 21
                font.weight: Font.Bold
                font.family: "Consolas"
                font.letterSpacing: 4
            }

            IconButton {
                iconSource: "icons/icon-copy.svg"
                visible: card.displayedPassword.length > 0
                onClicked: card.copyRequested(card.displayedPassword)
            }

            IconButton {
                iconSource: card.passwordHidden ? "icons/icon-eye-off.svg" : "icons/icon-eye.svg"
                visible: card.displayedPassword.length > 0
                onClicked: card.passwordHidden = !card.passwordHidden
            }

            IconButton {
                // Burns the current temporary password immediately:
                // the host rotates and prints the new one.
                iconSource: "icons/icon-refresh.svg"
                enabled: card.backend.running
                opacity: enabled ? 1.0 : 0.4
                onClicked: card.backend.rotatePassword()
            }

            Item { Layout.fillWidth: true }
        }

        Text {
            text: "主机指纹"
            color: Geist.inkTertiary
            font.pixelSize: 11
            Layout.topMargin: 16
            Layout.bottomMargin: 4
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Text {
                readonly property string raw: card.backend.hostFingerprint
                readonly property string grouped: raw.length === 64 ? raw.match(/.{8}/g).join(" ") : raw
                Layout.fillWidth: true
                text: raw.length > 0 ? grouped : "—"
                color: Geist.inkSecondary
                font.pixelSize: 12
                font.family: "Consolas"
                wrapMode: Text.WrapAnywhere
            }

            IconButton {
                iconSource: "icons/icon-copy.svg"
                visible: card.backend.hostFingerprint.length > 0
                onClicked: card.copyRequested(card.backend.hostFingerprint)
            }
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
