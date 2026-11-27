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
    required property bool autoConnect

    width: 900
    height: 600
    minimumWidth: 760
    minimumHeight: 500
    visible: true
    color: "#0c1117"
    title: remoteActive ? "TypeFast - " + remoteHost : "TypeFast"

    Material.theme: Material.Dark
    Material.accent: Material.Cyan
    Material.primary: Material.BlueGrey

    property bool remoteActive: false
    property string remoteHost: ""
    property int remotePort: 47800
    property string remotePin: ""

    function connectTo(host, port, pin) {
        remoteHost = host;
        remotePort = port;
        remotePin = pin;
        remoteActive = true;
    }

    function disconnectRemote() {
        remoteActive = false;
    }

    onActiveChanged: if (!active) remoteView.releaseKeys()

    Component.onCompleted: {
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
        if (autoConnect)
            connectTo(initialHost, initialPort, initialPin);
    }

    StackLayout {
        anchors.fill: parent
        currentIndex: root.remoteActive ? 1 : 0

        HomePage {
            initialHost: root.initialHost
            initialPort: root.initialPort
            initialPin: root.initialPin
            onConnectRequested: function(host, port, pin) { root.connectTo(host, port, pin); }
        }

        RemoteView {
            id: remoteView
            sessionActive: root.remoteActive
            host: root.remoteHost
            port: root.remotePort
            pin: root.remotePin
            onDisconnectRequested: root.disconnectRemote()
        }
    }
}
