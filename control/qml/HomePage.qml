import QtQuick
import remoteflashmain

// Control-center shell: page switching, the sidebar and the routing of page
// requests to the controller. All state lives in ControlCenter; these views
// only render it and emit user intent.
Item {
    id: shell

    required property var control  // ControlCenter

    property string initialHost: ""
    property int initialPort: 47800
    property string initialPassword: ""

    property string page: "home"

    function navigateTo(target) {
        // Settings are committed explicitly from the page footer. Reopening the
        // page reloads the persisted values, so leaving discards unsaved edits.
        if (target === "settings")
            settingsView.loadValues();
        page = target;
    }

    // CLI autoconnect path, also used when a later launch forwards its
    // arguments to this single instance.
    function connectFromCli(host, port, password, relay, relayKey, accountTicket, id, forceRelay) {
        navigateTo("home");
        control.connectFromCli(host, port, password, relay, relayKey, accountTicket, id, forceRelay);
    }

    Connections {
        target: shell.control

        function onConnectError(message) {
            shell.navigateTo("home");
            homeView.showConnectError(message);
        }
    }

    Rectangle {
        anchors.fill: parent
        color: Geist.pageBg
    }

    HomeView {
        id: homeView
        anchors.fill: parent
        visible: shell.page === "home"
        backend: shell.control.backend
        settings: shell.control.settings
        history: shell.control.devices
        initialTarget: shell.initialHost.length > 0 ? shell.initialHost : shell.control.settings.savedHost
        initialPassword: shell.initialPassword
        onConnectRequested: function(target, password) { shell.control.connectToTarget(target, password); }
        onCopyRequested: function(text) { shell.control.copyToClipboard(text); }
        onManageRequested: function(target, isId) { shell.control.devices.manage(target, isId); }
    }

    DevicesView {
        id: devicesView
        anchors.fill: parent
        visible: shell.page === "devices"
        model: shell.control.devices
        onConnectRequested: function(target, password) { shell.control.connectToTarget(target, password); }
        onCopyRequested: function(text) { shell.control.copyToClipboard(text); }
    }

    SettingsView {
        id: settingsView
        anchors.fill: parent
        visible: shell.page === "settings"
        settings: shell.control.settings
        backend: shell.control.backend
        account: shell.control.account
    }

    Sidebar {
        id: sidebar
        page: shell.page
        sessions: shell.control.sessions
        probe: shell.control.probe
        onNavigate: function(target) { shell.navigateTo(target); }
    }
}
