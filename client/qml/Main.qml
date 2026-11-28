import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import TypeFast

ApplicationWindow {
    id: root

    required property string initialHost
    required property int initialPort
    required property string initialPin
    required property string initialRelay
    required property string initialId
    required property bool initialForceRelay
    required property bool autoConnect

    width: 720
    height: 440
    minimumWidth: 660
    minimumHeight: 420
    visible: true
    color: "#fafafa"
    title: remoteActive ? "TypeFast - " + remoteHost : "TypeFast"

    Material.theme: Material.Light
    Material.accent: "#0070f3"
    Material.primary: "#171717"

    property bool remoteActive: false
    property string remoteHost: ""
    property int remotePort: 47800
    property string remotePin: ""
    property string remoteRelay: ""
    property string remoteId: ""
    property bool remoteForceRelay: false

    function connectTo(host, port, pin, relay, id, forceRelay) {
        remoteHost = host;
        remotePort = port;
        remotePin = pin;
        remoteRelay = relay === undefined ? "" : relay;
        remoteId = id === undefined ? "" : id;
        remoteForceRelay = forceRelay === undefined ? false : forceRelay;
        remoteActive = true;
        width = 1280;
        height = 800;
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
    }

    function disconnectRemote() {
        remoteActive = false;
        width = 720;
        height = 440;
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
    }

    onActiveChanged: if (!active) remoteView.releaseKeys()

    Component.onCompleted: {
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
        if (autoConnect)
            connectTo(initialHost, initialPort, initialPin, initialRelay, initialId, initialForceRelay);
    }

    StackLayout {
        anchors.fill: parent
        currentIndex: root.remoteActive ? 1 : 0

        HomePage {
            initialHost: root.initialHost
            initialPort: root.initialPort
            initialPin: root.initialPin
            onConnectRequested: function(host, port, pin, relay, id, forceRelay) { root.connectTo(host, port, pin, relay, id, forceRelay); }
        }

        RemoteView {
            id: remoteView
            sessionActive: root.remoteActive
            host: root.remoteHost
            port: root.remotePort
            pin: root.remotePin
            relay: root.remoteRelay
            remoteId: root.remoteId
            forceRelay: root.remoteForceRelay
            onDisconnectRequested: root.disconnectRemote()
        }
    }
}
