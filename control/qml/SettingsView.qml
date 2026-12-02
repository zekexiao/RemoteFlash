import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Settings page: single-column grouped row forms (share / connect) following
// the design mockup. Values load from the persisted Settings object when the
// page opens; edits stay local until the footer saves them with applyValues().
// Cancel reloads the persisted values, and leaving the page discards edits.
Item {
    id: view

    required property var settings  // persisted Settings object
    required property var backend   // HostProcess (disables port while running)
    required property var account   // AccountClient
    property bool permPasswordHidden: true

    LogManager {
        id: logManager
    }

    Timer {
        id: saveTimer
        interval: 3000
        onTriggered: view.savedMessage = ""
    }

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    // Fields are dirty when any of them differs from the persisted values.
    // Reading the fields here also makes the binding re-evaluate as they
    // change, so the footer buttons track edits without per-control handlers.
    readonly property bool dirty:
        intFrom(hostPortField.text, -1) !== settings.savedHostPort
        || intFrom(clientPortField.text, -1) !== settings.savedClientPort
        || intFrom(fpsField.text, -1) !== settings.savedFps
        || intFrom(bitrateField.text, -1) !== settings.savedBitrate
        || intFrom(monitorField.text, -1) !== settings.savedMonitor
        || codecBox.currentIndex !== settings.savedCodecIndex
        || chromaBox.currentIndex !== settings.savedChromaIndex
        || adaptiveBox.checked !== settings.savedAdaptive
        || relayField.text.trim() !== settings.savedRelay
        || relayKeyField.text !== settings.relayKey()
        || forceRelayBox.checked !== settings.savedForceRelay
        || permPasswordField.text !== settings.permanentPassword()
        || tempModeBox.currentIndex !== Math.max(0, Math.min(1, settings.savedTempPasswordMode))

    property string savedMessage: ""

    function save() {
        applyValues();
        permPasswordHidden = true;
        loadValues();  // normalize fields to the values that were persisted
        savedMessage = "设置已保存";
        saveTimer.restart();
    }

    function cancel() {
        permPasswordHidden = true;
        loadValues();
        savedMessage = "";
    }

    function loadValues() {
        hostPortField.text = String(settings.savedHostPort);
        fpsField.text = String(settings.savedFps);
        bitrateField.text = String(settings.savedBitrate);
        monitorField.text = String(settings.savedMonitor);
        codecBox.currentIndex = settings.savedCodecIndex;
        chromaBox.currentIndex = settings.savedChromaIndex;
        adaptiveBox.checked = settings.savedAdaptive;
        clientPortField.text = String(settings.savedClientPort);
        relayField.text = settings.savedRelay;
        relayKeyField.text = settings.relayKey()
        forceRelayBox.checked = settings.savedForceRelay;
        accountServerField.text = account.server;
        accountEmailField.text = account.email;
        permPasswordField.text = settings.permanentPassword();
        tempModeBox.currentIndex = Math.max(0, Math.min(1, settings.savedTempPasswordMode));
    }

    function applyValues() {
        settings.savedHostPort = intFrom(hostPortField.text, 47800);
        settings.savedClientPort = intFrom(clientPortField.text, 47800);
        settings.savedFps = intFrom(fpsField.text, 144);
        settings.savedBitrate = intFrom(bitrateField.text, 30);
        settings.savedMonitor = intFrom(monitorField.text, 0);
        settings.savedCodecIndex = codecBox.currentIndex;
        settings.savedChromaIndex = chromaBox.currentIndex;
        settings.savedAdaptive = adaptiveBox.checked;
        settings.savedRelay = relayField.text.trim();
        settings.setRelayKey(relayKeyField.text);
        settings.savedForceRelay = forceRelayBox.checked;
        const perm = permPasswordField.text;
        if ((perm.length === 0 || perm.length >= 4) && perm !== settings.permanentPassword()) {
            settings.setPermanentPassword(perm);
            backend.setPermanentPasswordLive(perm);
        }
        if (tempModeBox.currentIndex !== settings.savedTempPasswordMode) {
            settings.savedTempPasswordMode = tempModeBox.currentIndex;
            backend.setTempPasswordModeLive(tempModeBox.currentIndex);
        }
        backend.applyConfig(settings.savedHostPort, settings.savedFps, settings.savedBitrate,
                            settings.savedCodecIndex === 0 ? "hevc" : "h264", settings.chromaName(),
                            settings.savedMonitor, settings.savedAdaptive, settings.permanentPassword(),
                            settings.savedRelay, settings.relayKey(), settings.savedForceRelay, settings.savedTempPasswordMode);
    }

    Flickable {
        anchors.top: parent.top
        anchors.bottom: actionBar.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 190
        contentWidth: width
        contentHeight: column.implicitHeight + 44
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: column
            x: 22
            y: 22
            width: Math.min(parent ? parent.width - 44 : 560, 560)
            spacing: 16

            Text {
                text: "设置"
                color: Geist.ink
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }

            // ---- share section ----
            Rectangle {
                Layout.fillWidth: true
                radius: 10
                color: "#ffffff"
                border.color: Geist.line
                implicitHeight: shareColumn.implicitHeight + 1

                ColumnLayout {
                    id: shareColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    spacing: 0

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.margins: 18
                        Layout.topMargin: 13
                        Layout.bottomMargin: 10
                        spacing: 2

                        Text {
                            text: "共享"
                            color: Geist.ink
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }

                        Text {
                            text: "本机作为被控端的采集与编码参数"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: Geist.line }

                    FormRow {
                        label: "长期密码"
                        RowLayout {
                            spacing: 6

                            GeistField {
                                id: permPasswordField
                                Layout.fillWidth: true
                                hint: "4-32 个字符，留空则不启用"
                                font.family: "Consolas"
                                maximumLength: 32
                                echoMode: view.permPasswordHidden ? TextInput.Password : TextInput.Normal
                                selectByMouse: true
                                implicitHeight: 34
                            }

                            IconButton {
                                iconSource: view.permPasswordHidden ? "icons/icon-eye-off.svg" : "icons/icon-eye.svg"
                                onClicked: view.permPasswordHidden = !view.permPasswordHidden
                            }
                        }
                    }

                    FormRow {
                        label: "临时密码"
                        labelSub: "自动更新"

                        ColumnLayout {
                            spacing: 4

                            GeistComboBox {
                                id: tempModeBox
                                Layout.fillWidth: true
                                implicitHeight: 34
                                font.pixelSize: 13
                                model: ["连接成功后更新", "每天更新"]
                            }

                            Text {
                                text: tempModeBox.currentIndex === 1 ? "当天内可重复连接，跨天后自动更新" : "首次成功连接后自动更新"
                                color: Geist.inkTertiary
                                font.pixelSize: 10
                            }
                        }
                    }

                    FormRow {
                        label: "端口"
                        GeistField {
                            id: hostPortField
                            Layout.preferredWidth: 88
                            enabled: !view.backend.running
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 65535 }
                            font.family: "Consolas"
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: "帧率上限"
                        RowLayout {
                            spacing: 8

                            GeistField {
                                id: fpsField
                                Layout.preferredWidth: 88
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 1; top: 1000 }
                                font.family: "Consolas"
                                implicitHeight: 34
                            }

                            Text { text: "fps"; color: Geist.inkTertiary; font.pixelSize: 13 }
                        }
                    }

                    FormRow {
                        label: "码率上限"
                        RowLayout {
                            spacing: 8

                            GeistField {
                                id: bitrateField
                                Layout.preferredWidth: 88
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 1; top: 500 }
                                font.family: "Consolas"
                                implicitHeight: 34
                            }

                            Text { text: "Mbps"; color: Geist.inkTertiary; font.pixelSize: 13 }
                        }
                    }

                    FormRow {
                        label: "编码"
                        GeistComboBox {
                            id: codecBox
                            Layout.fillWidth: true
                            implicitHeight: 34
                            font.pixelSize: 13
                            model: ["HEVC（推荐）", "H.264"]
                        }
                    }

                    FormRow {
                        label: "色彩"
                        ColumnLayout {
                            spacing: 2

                            GeistComboBox {
                                id: chromaBox
                                Layout.fillWidth: true
                                implicitHeight: 34
                                font.pixelSize: 13
                                model: ["4:2:0（推荐）", "4:4:4（彩色细节）", "灰度（省码率）"]
                            }

                            Text {
                                text: "4:4:4 保留彩色文字和细线，客户端走软件解码；灰度在主机去色，码率更低"
                                color: Geist.inkTertiary
                                font.pixelSize: 10
                                wrapMode: Text.Wrap
                                Layout.fillWidth: true
                            }
                        }
                    }

                    FormRow {
                        label: "显示器编号"
                        GeistField {
                            id: monitorField
                            Layout.preferredWidth: 88
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 0; top: 64 }
                            font.family: "Consolas"
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: ""
                        last: true

                        ColumnLayout {
                            spacing: 2

                            CheckBox {
                                id: adaptiveBox
                                text: "自适应码率和帧率"
                                font.pixelSize: 13
                                padding: 0
                            }

                            Text {
                                text: "按网络状况自动调节，弱网保流畅（推荐）"
                                color: Geist.inkTertiary
                                font.pixelSize: 10
                                leftPadding: 26
                            }
                        }
                    }
                }
            }

            // ---- connect section ----
            Rectangle {
                Layout.fillWidth: true
                radius: 10
                color: "#ffffff"
                border.color: Geist.line
                implicitHeight: connectColumn.implicitHeight + 1

                ColumnLayout {
                    id: connectColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    spacing: 0

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.margins: 18
                        Layout.topMargin: 13
                        Layout.bottomMargin: 10
                        spacing: 2

                        Text {
                            text: "连接"
                            color: Geist.ink
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }

                        Text {
                            text: "本机作为控制端连接其他设备"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: Geist.line }

                    FormRow {
                        label: "默认端口"
                        GeistField {
                            id: clientPortField
                            Layout.preferredWidth: 88
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 65535 }
                            font.family: "Consolas"
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: "中继服务器"
                        labelSub: "跨网络时需要"
                        GeistField {
                            id: relayField
                            Layout.fillWidth: true
                            hint: "可选，主机名或 IP"
                            font.family: "Consolas"
                            selectByMouse: true
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: "中继密钥"
                        labelSub: "中继启用访问密钥时填写"
                        GeistField {
                            id: relayKeyField
                            Layout.fillWidth: true
                            hint: "留空表示中继不校验密钥"
                            echoMode: TextInput.Password
                            font.family: "Consolas"
                            selectByMouse: true
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: ""
                        last: true

                        ColumnLayout {
                            spacing: 2

                            CheckBox {
                                id: forceRelayBox
                                text: "强制中继模式"
                                font.pixelSize: 13
                                padding: 0
                            }

                            Text {
                                text: "所有流量经中继转发，不尝试直连和打洞"
                                color: Geist.inkTertiary
                                font.pixelSize: 10
                                leftPadding: 26
                            }
                        }
                    }
                }
            }

            // ---- account section ----
            Rectangle {
                Layout.fillWidth: true
                radius: 10
                color: "#ffffff"
                border.color: Geist.line
                implicitHeight: accountColumn.implicitHeight + 1

                ColumnLayout {
                    id: accountColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    spacing: 0

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.margins: 18
                        Layout.topMargin: 13
                        Layout.bottomMargin: 10
                        spacing: 2

                        Text {
                            text: "账号（可选）"
                            color: Geist.ink
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }

                        Text {
                            text: "登录后由账号服务器签发设备证书和会话票据；不登录仍可用中继密钥连接"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: Geist.line }

                    FormRow {
                        label: "账号服务器"
                        GeistField {
                            id: accountServerField
                            Layout.fillWidth: true
                            hint: "https://account.example.com"
                            font.family: "Consolas"
                            selectByMouse: true
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: "邮箱"
                        GeistField {
                            id: accountEmailField
                            Layout.fillWidth: true
                            hint: "you@example.com"
                            selectByMouse: true
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: "密码"
                        GeistField {
                            id: accountPasswordField
                            Layout.fillWidth: true
                            echoMode: TextInput.Password
                            implicitHeight: 34
                        }
                    }

                    FormRow {
                        label: ""
                        last: true

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            RowLayout {
                                spacing: 8

                                GeistButton {
                                    text: account.signedIn ? "重新登录" : "登录"
                                    implicitHeight: 34
                                    implicitWidth: 96
                                    onClicked: account.login(accountServerField.text, accountEmailField.text,
                                                             accountPasswordField.text)
                                }

                                GeistButton {
                                    text: "退出登录"
                                    visible: account.signedIn
                                    implicitHeight: 34
                                    implicitWidth: 96
                                    onClicked: account.logout()
                                }

                                GeistButton {
                                    text: "注册本机共享"
                                    visible: account.signedIn
                                    implicitHeight: 34
                                    implicitWidth: 120
                                    onClicked: {
                                        const id = account.enrollHost("我的电脑");
                                        if (id.length > 0 && backend.running)
                                            accountStatus.text = "设备已注册，请关闭再开启共享以加载证书";
                                    }
                                }

                                Item { Layout.fillWidth: true }
                            }

                            Text {
                                id: accountStatus
                                text: account.status
                                color: Geist.inkTertiary
                                font.pixelSize: 11
                            }

                            Text {
                                visible: account.signedIn
                                text: "套餐：" + (account.plan.length > 0 ? account.plan : "free")
                                      + (account.accountDeviceId.length > 0 ? "  ·  本机设备 " + account.accountDeviceId : "")
                                color: Geist.inkTertiary
                                font.pixelSize: 11
                            }

                            Repeater {
                                model: account.devices
                                delegate: Text {
                                    required property var modelData
                                    text: modelData["deviceId"] + "  " + modelData["name"]
                                    color: Geist.ink
                                    font.pixelSize: 12
                                    font.family: "Consolas"
                                }
                            }

                            GeistButton {
                                text: "刷新设备列表"
                                visible: account.signedIn
                                implicitHeight: 30
                                implicitWidth: 120
                                onClicked: account.refreshDevices()
                            }
                        }
                    }
                }
            }

            // ---- log section ----
            Rectangle {
                Layout.fillWidth: true
                radius: 10
                color: "#ffffff"
                border.color: Geist.line
                implicitHeight: logColumn.implicitHeight + 1

                ColumnLayout {
                    id: logColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    spacing: 0

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.margins: 18
                        Layout.topMargin: 13
                        Layout.bottomMargin: 10
                        spacing: 2

                        Text {
                            text: "日志"
                            color: Geist.ink
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }

                        Text {
                            text: "各进程的运行日志，保留最近 7 天，过期自动删除"
                            color: Geist.inkTertiary
                            font.pixelSize: 11
                        }
                    }

                    Rectangle { Layout.fillWidth: true; height: 1; color: Geist.line }

                    FormRow {
                        label: "日志目录"
                        last: true

                        ColumnLayout {
                            spacing: 8

                            Text {
                                text: logManager.logDir
                                color: Geist.inkTertiary
                                font.pixelSize: 11
                                font.family: "Consolas"
                                elide: Text.ElideMiddle
                                Layout.fillWidth: true
                            }

                            RowLayout {
                                spacing: 8

                                GeistButton {
                                    text: "打开目录"
                                    implicitHeight: 34
                                    implicitWidth: 96
                                    onClicked: logManager.openLogDir()
                                }

                                GeistButton {
                                    id: clearButton
                                    text: "清除日志"
                                    implicitHeight: 34
                                    implicitWidth: 96
                                    onClicked: {
                                        const locked = logManager.clearLogs();
                                        clearFeedback.text = locked === 0
                                            ? "已清除全部日志文件"
                                            : "已清除，" + locked + " 个文件正被运行中的进程占用";
                                        feedbackTimer.restart();
                                    }
                                }

                                Text {
                                    id: clearFeedback
                                    color: Geist.inkTertiary
                                    font.pixelSize: 11
                                    visible: text.length > 0
                                }

                                Timer {
                                    id: feedbackTimer
                                    interval: 4000
                                    onTriggered: clearFeedback.text = ""
                                }
                            }
                        }
                    }
                }
            }

            Item { height: 4 }
        }
    }

    // ---- action bar ---- pinned to the bottom so save/cancel stay visible
    // while the form scrolls.
    Rectangle {
        id: actionBar

        anchors.left: parent.left
        anchors.leftMargin: 190
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 58
        color: "#ffffff"

        Rectangle {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: 1
            color: Geist.line
        }

        Item {
            x: 22
            width: Math.min(actionBar.width - 44, 560)
            height: 34
            anchors.verticalCenter: parent.verticalCenter

            Text {
                anchors.left: parent.left
                anchors.right: buttonRow.left
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                text: view.dirty ? "有未保存的更改" : view.savedMessage
                color: view.dirty ? Geist.inkTertiary : Geist.successText
                font.pixelSize: 11
                elide: Text.ElideRight
                visible: text.length > 0
            }

            Row {
                id: buttonRow
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8

                GeistButton {
                    text: "取消"
                    implicitWidth: 76
                    implicitHeight: 34
                    font.pixelSize: 13
                    enabled: view.dirty
                    onClicked: view.cancel()
                }

                GeistButton {
                    text: "保存"
                    primary: true
                    implicitWidth: 76
                    implicitHeight: 34
                    font.pixelSize: 13
                    enabled: view.dirty
                    onClicked: view.save()
                }
            }
        }
    }
}
