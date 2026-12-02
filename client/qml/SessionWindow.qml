import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import remoteflash

// One independent top-level window per remote session, Sunlogin-style: it can
// be maximized, fullscreened (toolbar button) and moved across monitors on its
// own. The window lifetime is the session lifetime; closing it ends the
// session. While the remote picture has focus every key goes to the host, so
// F11 is not a local shortcut.
ApplicationWindow {
    id: win

    property string target: ""
    property string skey: ""
    property string host: ""
    property int port: 47800
    property string password: ""
    property string relay: ""
    property string relayKey: ""
    property string accountTicketPath: ""
    property string remoteId: ""
    property bool forceRelay: false

    signal sessionClosed()

    width: 1280
    height: 800
    visible: true
    color: "black"
    title: "remoteflash - " + target

    Material.theme: Material.Light
    Material.accent: "#0070f3"
    Material.primary: "#171717"

    function toggleFullScreen() {
        visibility = visibility === Window.FullScreen ? Window.Windowed : Window.FullScreen;
    }

    Component.onCompleted: {
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
    }

    RemoteView {
        id: remoteView
        anchors.fill: parent
        sessionActive: true
        host: win.host
        port: win.port
        password: win.password
        relay: win.relay
        relayKey: win.relayKey
        accountTicketPath: win.accountTicketPath
        remoteId: win.remoteId
        forceRelay: win.forceRelay
        onDisconnectRequested: win.close()
        onFullscreenRequested: win.toggleFullScreen()
    }

    onActiveChanged: if (!active) remoteView.releaseKeys()

    onClosing: {
        remoteView.releaseKeys();
        win.sessionClosed();
    }
}
