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
    property var pendingConnects: ({})

    SecretStore {
        id: secrets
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
        property int savedChromaIndex: 0  // 0 4:2:0, 1 4:4:4, 2 grayscale
        property bool savedAdaptive: true
        property string savedRelay: ""
        property string savedRelayKey: ""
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

        function permanentPassword() { return secrets.unprotect(savedPermanentPassword); }
        function setPermanentPassword(p) { savedPermanentPassword = secrets.protect(p); }
        function relayKey() { return secrets.unprotect(savedRelayKey); }
        function setRelayKey(k) { savedRelayKey = secrets.protect(k); }
        function tempPassword() { return secrets.unprotect(savedTempPassword); }
        function setTempPassword(p) { savedTempPassword = secrets.protect(p); }
        function chromaName() {
            return savedChromaIndex === 1 ? "444" : (savedChromaIndex === 2 ? "gray" : "420");
        }
    }

    HostProcess {
        id: hostBackend

        onPasswordChanged: {
            if (password.length > 0)
                persisted.setTempPassword(password);
        }
        onDeviceIdChanged: {
            if (deviceId.length > 0)
                persisted.savedDeviceId = deviceId;
        }
    }

    AccountClient {
        id: account
    }

    DeviceModel {
        id: deviceModel
    }

    RelayProbe {
        id: relayProbe
        server: persisted.savedRelay
        relayKey: persisted.relayKey()
    }

    SessionLauncher {
        id: sessions
        accountClient: account

        onSessionConnected: function(skey) {
            const pending = home.pendingConnects[skey];
            if (pending) {
                deviceModel.touch(pending.target, pending.password, pending.isId);
                delete home.pendingConnects[skey];
            }
        }
        onSessionEnded: function(skey, secs) {
            deviceModel.recordDuration(skey, secs);
        }
        onLaunchFailed: function(target, reason) {
            homeView.showConnectError("无法启动会话进程：" + reason);
        }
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
        // Accept the 3-3-3 presentation shown in the UI; the device ID is
        // stored compact so it keys the same device record everywhere.
        const compact = target.replace(/\s+/g, "");
        const isId = /^\d{9}$/.test(compact);
        if (isId)
            target = compact;
        if (isId && persisted.savedRelay.length === 0) {
            homeView.showConnectError("通过设备 ID 连接需要先在设置中配置中继服务器。");
            page = "home";
            return;
        }
        persisted.savedHost = target;
        const skey = (isId ? "id:" : "ip:") + target;
        pendingConnects[skey] = { target: target, password: password, isId: isId };
        let ticket = "";
        if (isId && account.signedIn && account.hasDevice(target)) {
            ticket = account.ticketFor(target);
            if (ticket === "") {
                homeView.showConnectError("无法获取账号票据：" + account.status);
                page = "home";
                return;
            }
        }
        sessions.launch(target, isId ? "" : target, persisted.savedClientPort, password,
                        persisted.savedRelay, persisted.relayKey(), ticket, isId ? target : "",
                        persisted.savedForceRelay, ticket !== "");
    }

    // CLI autoconnect path: same launch, but with the values given on the
    // command line rather than the persisted settings.
    function connectFromCli(host, port, password, relay, relayKey, accountTicket, id, forceRelay) {
        const target = id.length > 0 ? id : host;
        const skey = (id.length > 0 ? "id:" : "ip:") + target;
        pendingConnects[skey] = { target: target, password: password, isId: id.length > 0 };
        sessions.launch(target, host, port, password, relay, relayKey, accountTicket, id, forceRelay, false);
    }

    function navigateTo(target) {
        // Settings are committed explicitly from the page footer. Reopening the
        // page reloads the persisted values, so leaving discards unsaved edits.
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
        onManageRequested: function(target, isId) { deviceModel.manage(target, isId); }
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
        account: account
    }

    Sidebar {
        id: sidebar
        page: home.page
        sessions: sessions
        probe: relayProbe
        onNavigate: function(target) { home.navigateTo(target); }
    }

    Component.onCompleted: {
        if (persisted.savedPermanentPassword.length > 0 && persisted.savedPermanentPassword.indexOf("dpapi:") !== 0)
            persisted.setPermanentPassword(persisted.savedPermanentPassword);
        if (persisted.savedTempPassword.length > 0 && persisted.savedTempPassword.indexOf("dpapi:") !== 0)
            persisted.setTempPassword(persisted.savedTempPassword);
        // The allow-remote toggle is persistent user intent: honor it at
        // startup so the machine stays shareable across app restarts.
        if (persisted.savedAllowRemote && hostBackend.available && !hostBackend.running) {
            hostBackend.start(persisted.savedHostPort, persisted.savedFps, persisted.savedBitrate,
                              persisted.savedCodecIndex === 0 ? "hevc" : "h264", persisted.chromaName(),
                              persisted.savedMonitor, persisted.savedAdaptive, persisted.permanentPassword(),
                              persisted.savedRelay, persisted.relayKey(), persisted.savedForceRelay,
                              persisted.savedTempPasswordMode);
        }
    }
}
