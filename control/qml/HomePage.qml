import QtCore
import QtQuick
import QtQuick.Controls
import remoteflashmain

// Control-center shell: owns the backend objects (settings, host process,
// history, relay probe, session launcher) and switches between the home,
// history and settings views. All visual styling lives in the shared Geist
// components compiled into every remoteflash module.
Item {
    id: home

    property string initialHost: ""
    property int initialPort: 47800
    property string initialPassword: ""

    property string page: "home"

    Settings {
        id: legacyPersisted
        category: "remoteflash"
        property string savedPermanentPin: ""
    }

    Settings {
        id: persisted
        category: "remoteflash"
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
        property string savedPermanentPassword: ""
        property int savedTempPasswordMode: 0  // 0 after-use, 1 daily
        property bool savedAllowRemote: false
        // Cached copies of the host-owned credentials. The host persists its
        // temporary password across restarts, so the last-seen values stay
        // accurate while the backend is off - which is what lets the home card
        // show them unconditionally.
        property string savedTempPassword: ""
        property string savedDeviceId: ""
    }

    HostProcess {
        id: hostBackend

        onPasswordChanged: {
            if (password.length > 0)
                persisted.savedTempPassword = password;
        }
        onDeviceIdChanged: {
            if (deviceId.length > 0)
                persisted.savedDeviceId = deviceId;
        }
    }

    DeviceModel {
        id: deviceModel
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

    function copyToClipboard(text) {
        clipboardHelper.text = text;
        clipboardHelper.selectAll();
        clipboardHelper.copy();
        clipboardHelper.select(0, 0);
    }

    function connectToTarget(target, password) {
        const isId = /^\d{9}$/.test(target);
        if (isId && persisted.savedRelay.length === 0) {
            homeView.showConnectError("通过设备 ID 连接需要先在设置中配置中继服务器。");
            page = "home";
            return;
        }
        persisted.savedHost = target;
        deviceModel.touch(target, password, isId);
        sessions.launch(target, isId ? "" : target, persisted.savedClientPort, password,
                        persisted.savedRelay, isId ? target : "", persisted.savedForceRelay);
    }

    // CLI autoconnect path: same launch, but with the values given on the
    // command line rather than the persisted settings.
    function connectFromCli(host, port, password, relay, id, forceRelay) {
        const target = id.length > 0 ? id : host;
        sessions.launch(target, host, port, password, relay, id, forceRelay);
    }

    function navigateTo(target) {
        if (page === "settings" && target !== "settings")
            settingsView.applyValues();
        if (target === "settings")
            settingsView.loadValues();
        page = target;
    }

    Rectangle {
        anchors.fill: parent
        color: Geist.pageBg
    }

    HomeView {
        id: homeView
        anchors.fill: parent
        visible: home.page === "home"
        backend: hostBackend
        settings: persisted
        history: deviceModel
        initialTarget: home.initialHost.length > 0 ? home.initialHost : persisted.savedHost
        initialPassword: home.initialPassword
        onConnectRequested: function(target, password) { home.connectToTarget(target, password); }
        onCopyRequested: function(text) { home.copyToClipboard(text); }
    }

    DevicesView {
        id: devicesView
        anchors.fill: parent
        visible: home.page === "devices"
        model: deviceModel
        onConnectRequested: function(target, password) { home.connectToTarget(target, password); }
    }

    SettingsView {
        id: settingsView
        anchors.fill: parent
        visible: home.page === "settings"
        settings: persisted
        backend: hostBackend
    }

    Sidebar {
        id: sidebar
        page: home.page
        sessions: sessions
        probe: relayProbe
        onNavigate: function(target) { home.navigateTo(target); }
    }

    Component.onCompleted: {
        if (persisted.savedPermanentPassword.length === 0 && legacyPersisted.savedPermanentPin.length > 0) {
            persisted.savedPermanentPassword = legacyPersisted.savedPermanentPin;
            legacyPersisted.savedPermanentPin = "";
        }
        // The allow-remote toggle is persistent user intent: honor it at
        // startup so the machine stays shareable across app restarts.
        if (persisted.savedAllowRemote && hostBackend.available && !hostBackend.running) {
            hostBackend.start(persisted.savedHostPort, persisted.savedFps, persisted.savedBitrate,
                              persisted.savedCodecIndex === 0 ? "hevc" : "h264",
                              persisted.savedMonitor, persisted.savedAdaptive, persisted.savedPermanentPassword,
                              persisted.savedRelay, persisted.savedForceRelay, persisted.savedTempPasswordMode);
        }
    }
}
