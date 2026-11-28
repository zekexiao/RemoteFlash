import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import TypeFastMain

Item {
    id: home

    property string initialHost: ""
    property int initialPort: 47800
    property string initialPin: ""

    property string page: "home"

    // Vercel Geist palette
    readonly property color ink: "#171717"
    readonly property color inkSecondary: "#666666"
    readonly property color inkTertiary: "#999999"
    readonly property color line: "#eaeaea"
    readonly property color lineHover: "#a3a3a3"
    readonly property color accent: "#0070f3"
    readonly property color danger: "#ee0000"
    readonly property color pageBg: "#fafafa"

    component VButton: Button {
        id: btn
        property bool primary: false
        hoverEnabled: true
        padding: 0
        implicitHeight: 34
        font.pixelSize: 13
        contentItem: Text {
            text: btn.text
            color: btn.enabled ? (btn.primary ? "#ffffff" : "#171717") : "#999999"
            font.pixelSize: 13
            font.weight: Font.Medium
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 6
            color: !btn.enabled ? "#f5f5f5"
                 : btn.primary ? (btn.pressed ? "#383838" : btn.hovered ? "#383838" : "#000000")
                 : (btn.pressed ? "#ededed" : btn.hovered ? "#f7f7f7" : "#ffffff")
            border.color: btn.primary ? "transparent" : (btn.hovered && btn.enabled ? "#a3a3a3" : "#eaeaea")
        }
    }

    component VField: TextField {
        id: fld
        hoverEnabled: true
        implicitHeight: 34
        font.pixelSize: 13
        color: "#171717"
        placeholderTextColor: "#999999"
        selectedTextColor: "#ffffff"
        selectionColor: "#0070f3"
        background: Rectangle {
            radius: 6
            color: fld.enabled ? "#ffffff" : "#fafafa"
            border.width: fld.activeFocus ? 1 : 1
            border.color: fld.activeFocus ? "#0070f3" : (fld.hovered ? "#a3a3a3" : "#eaeaea")
        }
    }

    component NavItem: Rectangle {
        id: nav
        property string text: ""
        property bool active: false
        signal clicked()
        implicitHeight: 32
        radius: 6
        color: nav.active ? "#f0f0f0" : (navMouse.containsMouse ? "#f7f7f7" : "transparent")

        Text {
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: parent.left
            anchors.leftMargin: 10
            text: nav.text
            color: nav.active ? "#171717" : "#666666"
            font.pixelSize: 13
            font.weight: nav.active ? Font.Medium : Font.Normal
        }

        MouseArea {
            id: navMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: nav.clicked()
        }
    }

    component FieldLabel: Text {
        color: "#666666"
        font.pixelSize: 12
    }

    Settings {
        id: persisted
        category: "TypeFast"
        property string savedHost: ""
        property int savedClientPort: 47800
        property int savedHostPort: 47800
        property int savedFps: 144
        property int savedBitrate: 30
        property int savedMonitor: 0
        property int savedCodecIndex: 0
        property bool savedAdaptive: true
        property string savedRelay: ""
        property bool savedForceRelay: false
    }

    HostProcess {
        id: hostBackend
    }

    HistoryModel {
        id: historyModel
    }

    RelayProbe {
        id: relayProbe
        server: persisted.savedRelay
    }

    SessionLauncher {
        id: sessions
    }

    TextEdit {
        id: clipboardHelper
        visible: false
    }

    function loadSettingsValues() {
        hostPortField.text = String(persisted.savedHostPort);
        fpsField.text = String(persisted.savedFps);
        bitrateField.text = String(persisted.savedBitrate);
        monitorField.text = String(persisted.savedMonitor);
        codecBox.currentIndex = persisted.savedCodecIndex;
        adaptiveBox.checked = persisted.savedAdaptive;
        clientPortField.text = String(persisted.savedClientPort);
        relayField.text = persisted.savedRelay;
        forceRelayBox.checked = persisted.savedForceRelay;
    }

    function applySettingsValues() {
        persisted.savedHostPort = intFrom(hostPortField.text, 47800);
        persisted.savedClientPort = intFrom(clientPortField.text, 47800);
        persisted.savedFps = intFrom(fpsField.text, 144);
        persisted.savedBitrate = intFrom(bitrateField.text, 30);
        persisted.savedMonitor = intFrom(monitorField.text, 0);
        persisted.savedCodecIndex = codecBox.currentIndex;
        persisted.savedAdaptive = adaptiveBox.checked;
        persisted.savedRelay = relayField.text.trim();
        persisted.savedForceRelay = forceRelayBox.checked;
        page = "home";
    }

    function connectToTarget(target, pin) {
        clientError.text = "";
        const isId = /^\d{9}$/.test(target);
        if (isId && persisted.savedRelay.length === 0) {
            clientError.text = "通过设备 ID 连接需要先在设置中配置中继服务器。";
            page = "home";
            return;
        }
        persisted.savedHost = target;
        historyModel.add(target, pin, isId);
        sessions.launch(target, isId ? "" : target, persisted.savedClientPort, pin,
                        persisted.savedRelay, isId ? target : "", persisted.savedForceRelay);
    }

    // CLI autoconnect path: same launch, but with the values given on the
    // command line rather than the persisted settings.
    function connectFromCli(host, port, pin, relay, id, forceRelay) {
        const target = id.length > 0 ? id : host;
        sessions.launch(target, host, port, pin, relay, id, forceRelay);
    }

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    Component.onCompleted: {
        addressField.text = initialHost.length > 0 ? initialHost : persisted.savedHost;
        clientPinField.text = initialPin;
    }

    Rectangle {
        anchors.fill: parent
        color: home.pageBg
    }

    Rectangle {
        id: sidebar
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 128
        color: "#ffffff"

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 4

            Text {
                text: "TypeFast"
                color: home.ink
                font.pixelSize: 15
                font.weight: Font.DemiBold
                Layout.bottomMargin: 10
            }

            NavItem {
                Layout.fillWidth: true
                text: "主页"
                active: home.page === "home"
                onClicked: {
                    if (home.page === "settings")
                        home.applySettingsValues();
                    else
                        home.page = "home";
                }
            }

            NavItem {
                Layout.fillWidth: true
                text: "历史"
                active: home.page === "history"
                onClicked: {
                    if (home.page === "settings")
                        home.applySettingsValues();
                    home.page = "history";
                }
            }

            NavItem {
                Layout.fillWidth: true
                text: "设置"
                active: home.page === "settings"
                onClicked: {
                    home.loadSettingsValues();
                    home.page = "settings";
                }
            }

            Text {
                Layout.topMargin: 10
                text: "会话"
                color: home.inkTertiary
                font.pixelSize: 10
                visible: sessions.count > 0
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.topMargin: 2
                clip: true
                spacing: 2
                visible: sessions.count > 0
                model: sessions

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
                        onClicked: sessions.raise(index)
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 4
                        spacing: 4

                        Rectangle {
                            width: 5
                            height: 5
                            radius: 2.5
                            color: "#2da44e"
                        }

                        Text {
                            Layout.fillWidth: true
                            text: target
                            color: home.ink
                            font.pixelSize: 12
                            font.family: "Consolas"
                            elide: Text.ElideRight
                        }

                        Text {
                            text: "×"
                            color: home.inkTertiary
                            font.pixelSize: 13
                            visible: sessionMouse.containsMouse

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: function(mouse) {
                                    mouse.accepted = true;
                                    sessions.closeAt(index);
                                }
                            }
                        }
                    }

                }
            }

            Item { Layout.fillHeight: true; visible: sessions.count === 0 }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: home.line
                Layout.bottomMargin: 8
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    width: 6
                    height: 6
                    radius: 3
                    color: relayProbe.state === 2 ? "#2da44e"
                         : relayProbe.state === 1 ? "#e8a33d"
                         : relayProbe.state === 3 ? "#ee0000" : "#999999"
                }

                Text {
                    Layout.fillWidth: true
                    text: relayProbe.state === 2 ? "中继已连接"
                        : relayProbe.state === 1 ? "正在连接中继"
                        : relayProbe.state === 3 ? "中继不可达"
                        : "未配置中继"
                    color: relayProbe.state === 2 ? "#1a7f37" : home.inkSecondary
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
            color: home.line
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: 16
        anchors.rightMargin: 16
        anchors.bottomMargin: 16
        anchors.leftMargin: 148
        spacing: 14
        visible: home.page === "home"

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            // ---- Share card ----
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: 8
                color: "#ffffff"
                border.color: home.line

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true

                        Text {
                            text: "共享本机"
                            color: home.ink
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }

                        Item { Layout.fillWidth: true }

                        Rectangle {
                            radius: 999
                            color: hostBackend.running ? "#dafbe1" : "#f5f5f5"
                            border.color: hostBackend.running ? "#b4e2c1" : home.line
                            implicitWidth: statusRow.implicitWidth + 16
                            implicitHeight: 20

                            RowLayout {
                                id: statusRow
                                anchors.centerIn: parent
                                spacing: 5

                                Rectangle {
                                    width: 6
                                    height: 6
                                    radius: 3
                                    color: hostBackend.running ? "#2da44e" : "#999999"
                                }

                                Text {
                                    text: hostBackend.statusText
                                    color: hostBackend.running ? "#1a7f37" : "#666666"
                                    font.pixelSize: 11
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        radius: 6
                        color: "#fafafa"
                        border.color: home.line
                        implicitHeight: idPinColumn.implicitHeight + 20
                        visible: hostBackend.pin.length > 0

                        ColumnLayout {
                            id: idPinColumn
                            anchors.centerIn: parent
                            spacing: 2

                            Text {
                                Layout.alignment: Qt.AlignHCenter
                                text: "设备 ID"
                                color: home.inkTertiary
                                font.pixelSize: 11
                                visible: hostBackend.deviceId.length > 0
                            }

                            RowLayout {
                                Layout.alignment: Qt.AlignHCenter
                                spacing: 10
                                visible: hostBackend.deviceId.length > 0

                                Text {
                                    text: hostBackend.deviceId.length === 9
                                          ? hostBackend.deviceId.slice(0, 3) + " " + hostBackend.deviceId.slice(3, 6) + " " + hostBackend.deviceId.slice(6)
                                          : hostBackend.deviceId
                                    color: home.ink
                                    font.pixelSize: 24
                                    font.weight: Font.Bold
                                    font.family: "Consolas"
                                    font.letterSpacing: 3
                                }

                                Text {
                                    text: copyIdTimer.running ? "已复制" : "复制"
                                    color: copyIdTimer.running ? "#1a7f37" : home.accent
                                    font.pixelSize: 12

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            clipboardHelper.text = hostBackend.deviceId;
                                            clipboardHelper.selectAll();
                                            clipboardHelper.copy();
                                            clipboardHelper.select(0, 0);
                                            copyIdTimer.restart();
                                        }
                                    }

                                    Timer {
                                        id: copyIdTimer
                                        interval: 1500
                                    }
                                }
                            }

                            Text {
                                Layout.alignment: Qt.AlignHCenter
                                Layout.topMargin: 6
                                text: "配对 PIN"
                                color: home.inkTertiary
                                font.pixelSize: 11
                            }

                            RowLayout {
                                Layout.alignment: Qt.AlignHCenter
                                spacing: 10

                                Text {
                                    text: hostBackend.pin
                                    color: home.ink
                                    font.pixelSize: 24
                                    font.weight: Font.Bold
                                    font.family: "Consolas"
                                    font.letterSpacing: 6
                                }

                                Text {
                                    text: copyTimer.running ? "已复制" : "复制"
                                    color: copyTimer.running ? "#1a7f37" : home.accent
                                    font.pixelSize: 12

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            clipboardHelper.text = hostBackend.pin;
                                            clipboardHelper.selectAll();
                                            clipboardHelper.copy();
                                            clipboardHelper.select(0, 0);
                                            copyTimer.restart();
                                        }
                                    }

                                    Timer {
                                        id: copyTimer
                                        interval: 1500
                                    }
                                }
                            }
                        }
                    }

                    Item { Layout.fillHeight: true }

                    Text {
                        id: shareError
                        Layout.fillWidth: true
                        color: home.danger
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        visible: text.length > 0
                    }

                    VButton {
                        Layout.fillWidth: true
                        text: hostBackend.running ? "停止共享" : "开始共享"
                        primary: !hostBackend.running
                        onClicked: {
                            if (hostBackend.running) {
                                hostBackend.stop();
                                return;
                            }
                            if (!hostBackend.available) {
                                shareError.text = "未找到 tf_host.exe，请把它与界面程序放在同一目录。";
                                return;
                            }
                            shareError.text = "";
                            hostBackend.start(persisted.savedHostPort, persisted.savedFps, persisted.savedBitrate,
                                              persisted.savedCodecIndex === 0 ? "hevc" : "h264",
                                              persisted.savedMonitor, persisted.savedAdaptive, "", persisted.savedRelay,
                                              persisted.savedForceRelay);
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
                border.color: home.line

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 16
                    spacing: 8

                    Text {
                        text: "远程控制"
                        color: home.ink
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        Layout.bottomMargin: 2
                    }

                    FieldLabel { text: "设备 ID 或 IP 地址" }
                    VField {
                        id: addressField
                        Layout.fillWidth: true
                        placeholderText: "9 位设备 ID 或 IP 地址"
                        font.family: "Consolas"
                        selectByMouse: true
                    }

                    Item { height: 2 }

                    FieldLabel { text: "配对 PIN" }
                    VField {
                        id: clientPinField
                        Layout.fillWidth: true
                        placeholderText: "6 位数字"
                        font.family: "Consolas"
                        maximumLength: 6
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: RegularExpressionValidator { regularExpression: /\d{0,6}/ }
                        selectByMouse: true
                    }

                    Item { Layout.fillHeight: true }

                    Text {
                        id: clientError
                        Layout.fillWidth: true
                        color: home.danger
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        visible: text.length > 0
                    }

                    VButton {
                        Layout.fillWidth: true
                        text: "连接"
                        primary: true
                        enabled: addressField.text.trim().length > 0 && clientPinField.text.length === 6
                        onClicked: home.connectToTarget(addressField.text.trim(), clientPinField.text)
                    }
                }
            }
        }
    }

    Item {
        id: historyView
        anchors.fill: parent
        anchors.leftMargin: 128
        visible: home.page === "history"

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 20
            spacing: 12

            RowLayout {
                Layout.fillWidth: true

                Text {
                    text: "连接历史"
                    color: home.ink
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                }

                Item { Layout.fillWidth: true }

                VButton {
                    text: "清空"
                    implicitWidth: 64
                    implicitHeight: 28
                    visible: historyModel.count > 0
                    onClicked: historyModel.clearAll()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: home.line
            }

            Text {
                Layout.fillWidth: true
                Layout.fillHeight: true
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                text: "暂无连接记录"
                color: home.inkTertiary
                font.pixelSize: 13
                visible: historyModel.count === 0
            }

            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 8
                visible: historyModel.count > 0
                model: historyModel

                delegate: Rectangle {
                    required property string target
                    required property string pin
                    required property bool isId
                    required property string time
                    required property int index

                    width: ListView.view.width
                    height: 54
                    radius: 8
                    color: "#ffffff"
                    border.color: home.line

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 10
                        spacing: 8

                        ColumnLayout {
                            spacing: 2

                            Text {
                                text: target
                                color: home.ink
                                font.pixelSize: 14
                                font.weight: Font.Medium
                                font.family: "Consolas"
                            }

                            Text {
                                text: (isId ? "设备 ID" : "IP 直连") + " · " + time
                                color: home.inkTertiary
                                font.pixelSize: 11
                            }
                        }

                        Item { Layout.fillWidth: true }

                        VButton {
                            text: "连接"
                            primary: true
                            implicitWidth: 60
                            implicitHeight: 28
                            onClicked: home.connectToTarget(target, pin)
                        }

                        Text {
                            text: "×"
                            color: home.inkTertiary
                            font.pixelSize: 16
                            Layout.leftMargin: 2

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: historyModel.removeAt(index)
                            }
                        }
                    }
                }
            }
        }
    }

    Item {
        id: settingsView
        anchors.fill: parent
        anchors.leftMargin: 128
        visible: home.page === "settings"

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 20
            spacing: 12

            Text {
                Layout.fillWidth: true
                text: "设置"
                color: home.ink
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }

            Rectangle {
                Layout.fillWidth: true
                height: 1
                color: home.line
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 14

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: 8
                    color: "#ffffff"
                    border.color: home.line

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 16
                        spacing: 8

                        Text {
                            text: "共享"
                            color: home.ink
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                            Layout.bottomMargin: 2
                        }

                        GridLayout {
                            Layout.fillWidth: true
                            columns: 2
                            columnSpacing: 10
                            rowSpacing: 8

                            FieldLabel { text: "端口" }
                            VField {
                                id: hostPortField
                                Layout.fillWidth: true
                                enabled: !hostBackend.running
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 1; top: 65535 }
                            }

                            FieldLabel { text: "帧率上限" }
                            VField {
                                id: fpsField
                                Layout.fillWidth: true
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 1; top: 1000 }
                            }

                            FieldLabel { text: "码率上限 (Mbps)" }
                            VField {
                                id: bitrateField
                                Layout.fillWidth: true
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 1; top: 500 }
                            }

                            FieldLabel { text: "显示器编号" }
                            VField {
                                id: monitorField
                                Layout.fillWidth: true
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 0; top: 64 }
                            }

                            FieldLabel { text: "编码" }
                            ComboBox {
                                id: codecBox
                                Layout.fillWidth: true
                                implicitHeight: 34
                                font.pixelSize: 13
                                model: ["HEVC（推荐）", "H.264"]
                            }
                        }

                        CheckBox {
                            id: adaptiveBox
                            text: "自适应码率和帧率（推荐）"
                            font.pixelSize: 12
                        }

                        Item { Layout.fillHeight: true }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: 8
                    color: "#ffffff"
                    border.color: home.line

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 16
                        spacing: 8

                        Text {
                            text: "连接"
                            color: home.ink
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                            Layout.bottomMargin: 2
                        }

                        GridLayout {
                            Layout.fillWidth: true
                            columns: 2
                            columnSpacing: 10
                            rowSpacing: 8

                            FieldLabel { text: "默认端口" }
                            VField {
                                id: clientPortField
                                Layout.fillWidth: true
                                inputMethodHints: Qt.ImhDigitsOnly
                                validator: IntValidator { bottom: 1; top: 65535 }
                            }

                            FieldLabel { text: "中继服务器" }
                            VField {
                                id: relayField
                                Layout.fillWidth: true
                                placeholderText: "可选，主机名或 IP"
                                font.family: "Consolas"
                                selectByMouse: true
                            }
                        }

                        CheckBox {
                            id: forceRelayBox
                            text: "强制中继模式"
                            font.pixelSize: 12
                        }

                        Text {
                            Layout.fillWidth: true
                            text: "填了中继地址后：共享侧自动注册，连接侧直连失败时自动走中继，打洞成功后自动升级为直连。强制中继模式下所有流量经过中继，不尝试直连和打洞。"
                            color: "#999999"
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                        }

                        Item { Layout.fillHeight: true }
                    }
                }
            }
        }
    }
}
