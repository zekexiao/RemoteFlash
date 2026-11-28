import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Home page: the share-this-machine card and the connect-to-remote card,
// side by side. Owns the share-start logic; connections are reported up
// via connectRequested so the shell can record history and spawn sessions.
Item {
    id: view

    required property var backend      // HostProcess
    required property var settings     // persisted Settings object
    property string clipboardText: ""  // bound by the shell's copy helper
    property string initialTarget: ""
    property string initialPin: ""

    signal connectRequested(string target, string pin)
    signal copyRequested(string text)

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    RowLayout {
        anchors.fill: parent
        anchors.margins: 16
        anchors.leftMargin: 16 + 132
        spacing: 14

        // ---- Share card ----
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 8
            color: "#ffffff"
            border.color: Geist.line

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true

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
                                text: view.backend.statusText
                                color: view.backend.running ? Geist.successText : Geist.inkSecondary
                                font.pixelSize: 11
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    radius: 6
                    color: Geist.pageBg
                    border.color: Geist.line
                    implicitHeight: idPinColumn.implicitHeight + 20
                    visible: view.backend.pin.length > 0

                    ColumnLayout {
                        id: idPinColumn
                        anchors.centerIn: parent
                        spacing: 2

                        Text {
                            Layout.alignment: Qt.AlignHCenter
                            text: "设备 ID"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                            visible: view.backend.deviceId.length > 0
                        }

                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 10
                            visible: view.backend.deviceId.length > 0

                            Text {
                                text: view.backend.deviceId.length === 9
                                      ? view.backend.deviceId.slice(0, 3) + " " + view.backend.deviceId.slice(3, 6) + " " + view.backend.deviceId.slice(6)
                                      : view.backend.deviceId
                                color: Geist.ink
                                font.pixelSize: 24
                                font.weight: Font.Bold
                                font.family: "Consolas"
                                font.letterSpacing: 3
                            }

                            CopyLink {
                                copyText: view.backend.deviceId
                                onCopyRequested: view.copyRequested(copyText)
                            }
                        }

                        Text {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.topMargin: 6
                            text: "配对 PIN"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }

                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: 10

                            Text {
                                text: view.backend.pin
                                color: Geist.ink
                                font.pixelSize: 24
                                font.weight: Font.Bold
                                font.family: "Consolas"
                                font.letterSpacing: 6
                            }

                            CopyLink {
                                copyText: view.backend.pin
                                onCopyRequested: view.copyRequested(copyText)
                            }
                        }
                    }
                }

                Item { Layout.fillHeight: true }

                Text {
                    id: shareError
                    Layout.fillWidth: true
                    color: Geist.danger
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                }

                GeistButton {
                    Layout.fillWidth: true
                    text: view.backend.running ? "停止共享" : "开始共享"
                    primary: !view.backend.running
                    onClicked: {
                        if (view.backend.running) {
                            view.backend.stop();
                            return;
                        }
                        if (!view.backend.available) {
                            shareError.text = "未找到 remoteflash_host.exe，请把它与界面程序放在同一目录。";
                            return;
                        }
                        shareError.text = "";
                        view.backend.start(view.settings.savedHostPort, view.settings.savedFps, view.settings.savedBitrate,
                                           view.settings.savedCodecIndex === 0 ? "hevc" : "h264",
                                           view.settings.savedMonitor, view.settings.savedAdaptive, "", view.settings.savedRelay,
                                           view.settings.savedForceRelay);
                    }
                }
            }
        }

        // ---- Connect card ----
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 8
            color: "#ffffff"
            border.color: Geist.line

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 8

                Text {
                    text: "远程控制"
                    color: Geist.ink
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    Layout.bottomMargin: 2
                }

                FieldLabel { text: "设备 ID 或 IP 地址" }
                GeistField {
                    id: addressField
                    Layout.fillWidth: true
                    placeholderText: "9 位设备 ID 或 IP 地址"
                    font.family: "Consolas"
                    selectByMouse: true
                    text: view.initialTarget
                }

                Item { height: 2 }

                FieldLabel { text: "配对 PIN" }
                GeistField {
                    id: clientPinField
                    Layout.fillWidth: true
                    placeholderText: "6 位数字"
                    font.family: "Consolas"
                    maximumLength: 6
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /\d{0,6}/ }
                    selectByMouse: true
                    text: view.initialPin
                }

                Item { Layout.fillHeight: true }

                Text {
                    id: clientError
                    Layout.fillWidth: true
                    color: Geist.danger
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                }

                GeistButton {
                    Layout.fillWidth: true
                    text: "连接"
                    primary: true
                    enabled: addressField.text.trim().length > 0 && clientPinField.text.length === 6
                    onClicked: {
                        clientError.text = "";
                        view.connectRequested(addressField.text.trim(), clientPinField.text);
                    }
                }
            }
        }
    }

    // The shell owns the "ID needs a relay" validation; it reports back here.
    function showConnectError(message) {
        clientError.text = message;
    }
}
