import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import remoteflashmain

// Control-center window: small, holds the sidebar navigation (home, history,
// settings) and the list of active sessions. Every connection is a separate
// remoteflash_client --session process spawned by HomePage's SessionLauncher, so a
// decoder or driver crash takes down only that one window.
ApplicationWindow {
    id: root

    required property string initialHost
    required property int initialPort
    required property string initialPassword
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
    title: "remoteflash"

    Material.theme: Material.Light
    Material.accent: "#0070f3"
    Material.primary: "#171717"

    Component.onCompleted: {
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
        if (autoConnect)
            homePage.connectFromCli(initialHost, initialPort, initialPassword, initialRelay, initialId, initialForceRelay);
    }

    HomePage {
        id: homePage
        anchors.fill: parent
        initialHost: root.initialHost
        initialPort: root.initialPort
        initialPassword: root.initialPassword
    }
}
