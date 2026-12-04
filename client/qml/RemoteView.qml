import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflash

Item {
    id: root

    property string host: ""
    property int port: 47800
    property string password: ""
    property string relay: ""
    property string relayKey: ""
    property string accountTicketPath: ""
    property string remoteId: ""
    property bool forceRelay: false
    property bool sessionActive: false
    property bool showStats: true
    // Set after the connect grace period: the overlay stops explaining and only
    // reports that the attempt timed out and is still retrying.
    property bool connectTimedOut: false
    // 0: one-way (client -> host). The local system cursor stays visible and
    //    takes the shape the host reports; the host position is not drawn.
    // 1: two-way (game mode). The local cursor is hidden and the cursor is
    //    drawn where the host reports it, so host-side moves show up too.
    property int mouseMode: 0
    readonly property bool remoteCursorMode: mouseMode === 1

    signal disconnectRequested()
    signal fullscreenRequested()

    function releaseKeys() {
        video.releaseAllKeys();
    }

    // Per-target session configuration. The Qt Settings store is shared by
    // every remoteflash process, so the panel state survives both window
    // closing and full restarts, keyed by device id (or IP for direct
    // connections). Changes apply live and persist immediately.
    function cfgKey() {
        return (root.remoteId ? "id:" + root.remoteId : "ip:" + root.host);
    }

    Settings {
        id: sessCfg
        category: "sessioncfg"
    }

    function loadSessionConfig() {
        const key = root.cfgKey();
        video.cfgBitrateMbps = Number(sessCfg.value(key + "/bitrate", 8));
        video.cfgFps = Number(sessCfg.value(key + "/fps", 144));
        video.cfgClipboardSync = Number(sessCfg.value(key + "/clipboard", 0)) !== 0;
        root.mouseMode = Number(sessCfg.value(key + "/mouseMode", 0)) === 1 ? 1 : 0;
        root.showStats = Number(sessCfg.value(key + "/stats", 1)) !== 0;
        // Until the grip has been dragged the bar stays docked top-right.
        toolBar.customPos = Number(sessCfg.value(key + "/toolbarDocked", 0)) !== 0;
        toolBar.dragX = Number(sessCfg.value(key + "/toolbarX", 0));
        toolBar.dragY = Number(sessCfg.value(key + "/toolbarY", 0));
    }

    function saveSessionConfig() {
        const key = root.cfgKey();
        sessCfg.setValue(key + "/bitrate", video.cfgBitrateMbps);
        sessCfg.setValue(key + "/fps", video.cfgFps);
        sessCfg.setValue(key + "/clipboard", video.cfgClipboardSync ? 1 : 0);
        sessCfg.setValue(key + "/mouseMode", root.mouseMode);
        sessCfg.setValue(key + "/stats", root.showStats ? 1 : 0);
        sessCfg.setValue(key + "/toolbarDocked", toolBar.customPos ? 1 : 0);
        sessCfg.setValue(key + "/toolbarX", toolBar.x);
        sessCfg.setValue(key + "/toolbarY", toolBar.y);
    }

    // Host CursorShape numbers (protocol.h) to the local system cursor.
    function localCursorShape(shape) {
        switch (shape) {
        case 1: return Qt.IBeamCursor;
        case 2: return Qt.WaitCursor;
        case 3: return Qt.CrossCursor;
        case 4: return Qt.PointingHandCursor;
        case 5: return Qt.ForbiddenCursor;
        case 6: return Qt.SizeAllCursor;
        case 7: return Qt.SizeVerCursor;
        case 8: return Qt.SizeHorCursor;
        case 9: return Qt.SizeFDiagCursor;
        case 10: return Qt.SizeBDiagCursor;
        case 11: return Qt.BusyCursor;
        case 12: return Qt.WhatsThisCursor;
        case 13: return Qt.UpArrowCursor;
        default: return Qt.ArrowCursor;
        }
    }

    Component.onCompleted: loadSessionConfig()

    // SessionFail (session/stream_client.h): 0 none, 1 host key changed,
    // 2 version mismatch, 3 bad signature, 4 socket, 5 auth, 6 host key
    // rejected. It is cleared again by valid traffic, so it is shown only while
    // the session is down.
    function failMessage(reason) {
        switch (reason) {
        case 1: return "主机身份密钥已变更，已拒绝连接"
        case 2: return "协议版本不匹配，请同时升级两端"
        case 3: return "主机签名校验失败"
        case 4: return "网络不可用"
        case 5: return "密码错误"
        case 6: return "已拒绝主机指纹，未建立连接"
        default: return "连接超时"
        }
    }

    readonly property bool connectFailed: !video.connected && video.failReason !== 0

    function closeSession() {
        releaseKeys();
        disconnectRequested();
    }

    function videoContentRect() {
        if (video.videoWidth <= 0 || video.videoHeight <= 0)
            return Qt.rect(0, 0, video.width, video.height);
        const aspect = video.videoWidth / video.videoHeight;
        let w = video.width;
        let h = video.height;
        if (video.width / video.height > aspect)
            w = video.height * aspect;
        else
            h = video.width / aspect;
        return Qt.rect((video.width - w) / 2, (video.height - h) / 2, w, h);
    }

    function videoNormX(px) {
        const r = videoContentRect();
        return (px - r.x) / r.width;
    }

    function videoNormY(py) {
        const r = videoContentRect();
        return (py - r.y) / r.height;
    }

    onSessionActiveChanged: {
        connectTimedOut = false;
        if (sessionActive)
            video.forceActiveFocus();
        else
            video.releaseAllKeys();
    }

    // The view owns the keyboard while it has focus, so there is no local
    // shortcut to paste the client clipboard; the toolbar button does it.

    Rectangle {
        anchors.fill: parent
        color: "black"
    }

    VideoItem {
        id: video
        anchors.fill: parent
        host: root.sessionActive ? root.host : ""
        port: root.port
        password: root.password
        relay: root.sessionActive ? root.relay : ""
        relayKey: root.sessionActive ? root.relayKey : ""
        accountTicketPath: root.sessionActive ? root.accountTicketPath : ""
        remoteId: root.sessionActive ? root.remoteId : ""
        forceRelay: root.forceRelay
        focus: true

        // Fallback for events that reach Qt (injected input, or a hook that
        // could not be installed). The low-level hook normally owns the
        // keyboard while this view has focus. Ctrl+Alt+Del never reaches it.
        Keys.onPressed: function(ev) {
            if (!ev.isAutoRepeat)
                video.sendKey(ev.nativeScanCode, true);
            ev.accepted = true;
        }
        Keys.onReleased: function(ev) {
            if (!ev.isAutoRepeat)
                video.sendKey(ev.nativeScanCode, false);
            ev.accepted = true;
        }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: root.remoteCursorMode
                     ? (video.cursorVisible ? Qt.BlankCursor : Qt.ArrowCursor)
                     : (video.cursorVisible ? root.localCursorShape(video.cursorShape) : Qt.ArrowCursor)
        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton | Qt.BackButton | Qt.ForwardButton

        function tfButton(b) {
            if (b === Qt.LeftButton) return 0;
            if (b === Qt.RightButton) return 1;
            if (b === Qt.MiddleButton) return 2;
            if (b === Qt.BackButton) return 3;
            return 4;
        }

        onPressed: function(m) {
            video.forceActiveFocus();
            video.sendMouseButton(tfButton(m.button), true, root.videoNormX(m.x), root.videoNormY(m.y));
        }
        onPositionChanged: function(m) { video.sendMouseMove(root.videoNormX(m.x), root.videoNormY(m.y)); }
        onReleased: function(m) { video.sendMouseButton(tfButton(m.button), false, root.videoNormX(m.x), root.videoNormY(m.y)); }
        onWheel: function(w) {
            video.sendWheel(w.angleDelta.x, w.angleDelta.y, root.videoNormX(w.x), root.videoNormY(w.y));
        }
    }

    RemoteCursor {
        id: remoteCursor
        z: 10
        visible: root.remoteCursorMode && video.cursorVisible
        shape: video.cursorShape
        x: root.videoContentRect().x + video.cursorX * root.videoContentRect().width - hotspotX
        y: root.videoContentRect().y + video.cursorY * root.videoContentRect().height - hotspotY
    }

    Rectangle {
        id: connectOverlay
        z: 15
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 430)
        height: connectColumn.implicitHeight + 32
        radius: 12
        color: "#f2ffffff"
        border.color: "#d1d1d6"
        visible: !video.connected || video.videoWidth === 0

        ColumnLayout {
            id: connectColumn
            anchors.centerIn: parent
            width: parent.width - 32
            spacing: 10

            BusyIndicator {
                Layout.alignment: Qt.AlignHCenter
                running: connectOverlay.visible && !root.connectFailed && !video.hostKeyPending
                visible: !video.connected && !root.connectFailed && !video.hostKeyPending
            }

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                font.pixelSize: 17
                font.weight: Font.DemiBold
                text: root.connectFailed
                      ? root.failMessage(video.failReason)
                      : (video.hostKeyPending
                         ? "首次连接到这台主机"
                         : (!video.connected
                            ? (root.connectTimedOut ? "连接超时，正在重试…" : "正在连接远程主机...")
                            : "已连接，等待视频画面..."))
            }

            // Direct (IP) first contact: the host is authenticated only by the
            // fingerprint the user compares out of band. Nothing is opened
            // until "信任并连接" is pressed.
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                color: "#6e6e73"
                visible: video.hostKeyPending
                text: "请在主机控制中心的「共享本机」卡片里核对指纹，不一致时不要连接。\n" + video.hostKeyTarget
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: fingerprintLabel.implicitHeight + 16
                visible: video.hostKeyPending
                radius: 8
                color: "#f5f5f7"
                border.color: "#e0e0e5"

                Text {
                    id: fingerprintLabel
                    anchors.centerIn: parent
                    width: parent.width - 20
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WrapAnywhere
                    font.family: "Consolas"
                    font.pixelSize: 13
                    color: "#1d1d1f"
                    text: video.hostKeyFingerprint
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 2
                visible: video.hostKeyPending
                spacing: 10

                Item { Layout.fillWidth: true }

                GeistButton {
                    text: "取消"
                    onClicked: video.respondHostKey(false)
                }

                GeistButton {
                    text: "信任并连接"
                    primary: true
                    onClicked: video.respondHostKey(true)
                }
            }

            // Only a wrong or rotated password has something the user can act
            // on; every other failure just times out and retries by itself.
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                color: "#6e6e73"
                visible: text.length > 0
                text: root.connectFailed && video.failReason === 5
                      ? "请关闭此窗口，在控制中心使用正确的密码重新连接。"
                      : (!video.connected && !root.connectTimedOut && !root.connectFailed && !video.hostKeyPending
                         ? "首次连接可能需要几秒钟。"
                         : "")
            }
        }
    }

    // Floating session toolbar. It idles as a small status pill in the
    // corner; hovering or clicking it expands the tools, which fold back once
    // the pointer leaves. The grip drags it anywhere in the window (the
    // position is stored per device, double-click re-docks it). The settings
    // panel keeps it open while visible so the button that opened the panel
    // does not slide away.
    Rectangle {
        id: toolBar
        z: 20

        property bool expanded: false
        property bool dragging: false
        readonly property bool pinned: cfgPanel.visible

        // Docked to the top-right corner until the grip is dragged, after
        // which the stored position wins (and is clamped to the window).
        property bool customPos: false
        property real dragX: 0
        property real dragY: 0
        property real dragStartX: 0
        property real dragStartY: 0

        readonly property int expandedWidth: barRow.implicitWidth + 14
        readonly property int expandedHeight: barRow.implicitHeight + 10
        readonly property int collapsedWidth: 58
        readonly property int collapsedHeight: 28

        width: expanded || pinned ? expandedWidth : collapsedWidth
        height: expanded || pinned ? expandedHeight : collapsedHeight
        x: customPos ? Math.max(0, Math.min(dragX, root.width - width)) : Math.max(10, root.width - width - 10)
        y: customPos ? Math.max(0, Math.min(dragY, root.height - height)) : 10
        radius: expanded || pinned ? 8 : collapsedHeight / 2
        clip: true
        color: "#c0ffffff"
        border.color: "#d1d1d6"

        Behavior on width { NumberAnimation { duration: 170; easing.type: Easing.OutCubic } }
        Behavior on height { NumberAnimation { duration: 170; easing.type: Easing.OutCubic } }

        function open() {
            collapseTimer.stop();
            expanded = true;
        }

        function scheduleCollapse() {
            if (!pinned && !dragging && !barHover.hovered)
                collapseTimer.restart();
        }

        function beginDrag() {
            // Seed the stored position before switching to it, otherwise the
            // bar jumps to the stored (stale) coordinates on press.
            dragStartX = x;
            dragStartY = y;
            dragX = dragStartX;
            dragY = dragStartY;
            customPos = true;
        }

        function dragBy(dx, dy) {
            dragX = Math.max(0, Math.min(dragStartX + dx, Math.max(0, root.width - width)));
            dragY = Math.max(0, Math.min(dragStartY + dy, Math.max(0, root.height - height)));
        }

        HoverHandler {
            id: barHover
            onHoveredChanged: {
                if (hovered)
                    toolBar.open();
                else if (!toolBar.pinned && !toolBar.dragging)
                    collapseTimer.restart();
            }
        }

        // Collapsed state: connection dot plus a menu glyph.
        Item {
            anchors.fill: parent
            opacity: toolBar.expanded ? 0 : 1
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 120 } }

            Row {
                anchors.centerIn: parent
                spacing: 7

                StatusDot {
                    anchors.verticalCenter: parent.verticalCenter
                    dotColor: video.connected
                              ? Geist.success
                              : (root.connectFailed
                                 ? Geist.danger
                                 : (root.sessionActive ? Geist.warning : Geist.inkTertiary))
                }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "☰"
                    color: Geist.inkSecondary
                    font.pixelSize: 14
                }
            }

            MouseArea {
                anchors.fill: parent
                enabled: !toolBar.expanded
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    toolBar.open();
                    video.forceActiveFocus();
                }
            }
        }

        Row {
            id: barRow
            anchors.right: parent.right
            anchors.rightMargin: 7
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            opacity: toolBar.expanded ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 150 } }

            // Drag grip: drag to reposition the bar; double-click re-docks it
            // to the top-right corner.
            Item {
                width: 18
                height: 24
                anchors.verticalCenter: parent.verticalCenter

                Text {
                    anchors.centerIn: parent
                    text: "⠿"
                    color: gripHover.hovered ? Geist.ink : Geist.inkTertiary
                    font.pixelSize: 14
                }

                HoverHandler {
                    id: gripHover
                    cursorShape: Qt.SizeAllCursor
                }

                DragHandler {
                    target: null
                    onActiveChanged: {
                        toolBar.dragging = active;
                        if (active) {
                            toolBar.beginDrag();
                        } else {
                            root.saveSessionConfig();
                            toolBar.scheduleCollapse();
                        }
                    }
                    onActiveTranslationChanged: toolBar.dragBy(activeTranslation.x, activeTranslation.y)
                }

                TapHandler {
                    onDoubleTapped: {
                        toolBar.customPos = false;
                        root.saveSessionConfig();
                    }
                }
            }

            GeistButton {
                text: "全屏"
                focusPolicy: Qt.NoFocus
                onClicked: {
                    root.fullscreenRequested();
                    video.forceActiveFocus();
                }
            }

            GeistButton {
                text: "粘贴本机"
                focusPolicy: Qt.NoFocus
                onClicked: {
                    video.pasteClipboard();
                    video.forceActiveFocus();
                }
            }

            GeistButton {
                text: "设置"
                focusPolicy: Qt.NoFocus
                onClicked: {
                    cfgPanel.visible = !cfgPanel.visible;
                    video.forceActiveFocus();
                }
            }

            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 6

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "状态"
                    color: Geist.inkSecondary
                    font.pixelSize: 12
                }

                GeistSwitch {
                    id: statsSwitch
                    anchors.verticalCenter: parent.verticalCenter
                    checked: root.showStats
                    onToggled: {
                        root.showStats = !root.showStats;
                        root.saveSessionConfig();
                        video.forceActiveFocus();
                    }
                }
            }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 1
                height: 18
                color: Geist.line
            }

            GeistButton {
                text: "断开连接"
                primary: true
                focusPolicy: Qt.NoFocus
                onClicked: root.closeSession()
            }

            Item {
                width: 22
                height: 24
                anchors.verticalCenter: parent.verticalCenter

                Text {
                    anchors.centerIn: parent
                    text: "»"
                    color: foldArea.containsMouse ? Geist.ink : Geist.inkTertiary
                    font.pixelSize: 16
                }

                MouseArea {
                    id: foldArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        toolBar.expanded = false;
                        video.forceActiveFocus();
                    }
                }
            }
        }
    }

    Timer {
        id: collapseTimer
        interval: 2200
        onTriggered: {
            if (!barHover.hovered && !toolBar.pinned && !toolBar.dragging)
                toolBar.expanded = false;
        }
    }

    Rectangle {
        z: 18
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 10
        width: stats.implicitWidth + 14
        height: stats.implicitHeight + 10
        radius: 7
        color: "#a0000000"
        visible: root.showStats && stats.text.length > 0

        Text {
            id: stats
            anchors.centerIn: parent
            text: video.statsText
            color: "#40ff40"
            font.family: "Consolas"
            font.pixelSize: 13
        }
    }

    DropArea {
        id: fileDrop
        anchors.fill: parent
        z: 5
        onDropped: function(drop) {
            if (!drop.hasUrls)
                return;
            for (const u of drop.urls) {
                let p = String(u);
                if (p.startsWith("file:///"))
                    p = decodeURIComponent(p.substring(8));
                else
                    continue;
                video.sendFile(p);
            }
            drop.accepted = true;
        }

        Rectangle {
            anchors.fill: parent
            visible: fileDrop.containsDrag
            color: "#40000000"
            border.color: "#ffffff"
            border.width: 2

            Label {
                anchors.centerIn: parent
                text: "松开以发送文件到远程主机"
                color: "white"
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
        }
    }

    Rectangle {
        z: 19
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 12
        radius: 8
        color: "#e0ffffff"
        border.color: "#d1d1d6"
        width: 260
        height: transferColumn.implicitHeight + 18
        visible: video.fileTransferActive

        Column {
            id: transferColumn
            anchors.centerIn: parent
            width: parent.width - 18
            spacing: 6

            Label {
                width: parent.width
                elide: Text.ElideMiddle
                font.pixelSize: 12
                text: "发送 " + video.fileTransferName
                      + (video.fileQueueCount > 0 ? "（队列 +" + video.fileQueueCount + "）" : "")
            }

            Rectangle {
                width: parent.width
                height: 6
                radius: 3
                color: "#e5e5ea"

                Rectangle {
                    width: parent.width * video.fileTransferProgress
                    height: parent.height
                    radius: 3
                    color: "#007aff"
                }
            }

            Label {
                font.pixelSize: 11
                color: "#6e6e73"
                text: Math.round(video.fileTransferProgress * 100) + "%"
            }
        }
    }

    Rectangle {
        id: cfgPanel
        z: 25
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.topMargin: 56
        anchors.rightMargin: 10
        width: 250
        height: cfgColumn.implicitHeight + 24
        radius: 10
        color: "#f5ffffff"
        border.color: "#d1d1d6"
        visible: false

        // Unpin the toolbar when the panel closes; if the pointer is still
        // over the bar it stays open until it leaves.
        onVisibleChanged: if (!visible) toolBar.scheduleCollapse()

        Column {
            id: cfgColumn
            anchors.centerIn: parent
            width: parent.width - 24
            spacing: 10

            Label {
                text: "码率"
                font.pixelSize: 12
                color: "#6e6e73"
            }

            GeistComboBox {
                id: bitrateBox
                width: parent.width
                model: ["流畅 (4M)", "高清 (8M)", "超清 (14M)", "极致 (20M)"]
                readonly property var values: [4, 8, 14, 20]
                currentIndex: Math.max(0, values.indexOf(video.cfgBitrateMbps))
                onActivated: {
                    video.cfgBitrateMbps = values[currentIndex];
                    root.saveSessionConfig();
                    video.forceActiveFocus();
                }
            }

            Label {
                text: "帧率"
                font.pixelSize: 12
                color: "#6e6e73"
            }

            GeistComboBox {
                id: fpsBox
                width: parent.width
                model: ["30", "60", "100", "120", "144"]
                readonly property var values: [30, 60, 100, 120, 144]
                currentIndex: Math.max(0, values.indexOf(video.cfgFps))
                onActivated: {
                    video.cfgFps = values[currentIndex];
                    root.saveSessionConfig();
                    video.forceActiveFocus();
                }
            }

            Label {
                text: "鼠标模式"
                font.pixelSize: 12
                color: "#6e6e73"
            }

            GeistComboBox {
                id: mouseModeBox
                width: parent.width
                model: ["单向（本机 → 远程）", "双向（游戏模式）"]
                currentIndex: root.mouseMode
                onActivated: {
                    root.mouseMode = currentIndex;
                    root.saveSessionConfig();
                    video.forceActiveFocus();
                }
            }

            CheckBox {
                id: clipBox
                text: "同步剪贴板"
                checked: video.cfgClipboardSync
                onToggled: {
                    video.cfgClipboardSync = checked;
                    root.saveSessionConfig();
                    video.forceActiveFocus();
                }
            }
        }

        MouseArea {
            // swallow clicks so the panel never reaches the video input area
            anchors.fill: parent
            z: -1
        }
    }

    Timer {
        interval: 8000
        running: root.sessionActive && !video.connected && !root.connectTimedOut && !video.hostKeyPending
        onTriggered: root.connectTimedOut = true
    }
}
