import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import TypeFast

// Control-center window: small, holds the sidebar navigation (home, history,
// settings) and the list of active sessions. Every connection is a separate
// top-level SessionWindow so it can be maximized/fullscreened independently.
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
    title: "TypeFast"

    Material.theme: Material.Light
    Material.accent: "#0070f3"
    Material.primary: "#171717"

    property var sessionWindows: []

    ListModel {
        id: sessionModel
    }

    Component {
        id: sessionWindowComponent
        SessionWindow {}
    }

    function connectTo(host, port, pin, relay, id, forceRelay) {
        const target = id.length > 0 ? id : host;
        const skey = (id.length > 0 ? "id:" : "ip:") + target;
        for (let i = 0; i < sessionWindows.length; ++i) {
            if (sessionWindows[i].skey === skey) {
                raiseSession(i);
                return;
            }
        }
        const win = sessionWindowComponent.createObject(null, {
            target: target,
            skey: skey,
            host: host,
            port: port,
            pin: pin,
            relay: relay,
            remoteId: id,
            forceRelay: forceRelay === undefined ? false : forceRelay,
        });
        win.sessionClosed.connect(function() { onSessionWindowClosed(win); });
        sessionWindows.push(win);
        sessionModel.append({ skey: skey, target: target });
    }

    function onSessionWindowClosed(win) {
        const idx = sessionWindows.indexOf(win);
        if (idx >= 0) {
            sessionWindows.splice(idx, 1);
            sessionModel.remove(idx);
        }
        win.destroy();
    }

    function raiseSession(index) {
        if (index < 0 || index >= sessionWindows.length)
            return;
        const win = sessionWindows[index];
        if (!win.visible)
            win.show();
        if (win.visibility === Window.Minimized)
            win.visibility = Window.Windowed;
        win.raise();
        win.requestActivate();
    }

    function closeSessionAt(index) {
        if (index >= 0 && index < sessionWindows.length)
            sessionWindows[index].close();
    }

    onClosing: {
        for (const win of sessionWindows)
            win.close();
    }

    Component.onCompleted: {
        const scale = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1;
        x = Math.max(0, Screen.width / scale / 2 - width / 2);
        y = Math.max(0, Screen.height / scale / 2 - height / 2);
        if (autoConnect)
            connectTo(initialHost, initialPort, initialPin, initialRelay, initialId, initialForceRelay);
    }

    HomePage {
        anchors.fill: parent
        initialHost: root.initialHost
        initialPort: root.initialPort
        initialPin: root.initialPin
        sessionListModel: sessionModel
        onConnectRequested: function(host, port, pin, relay, id, forceRelay) { root.connectTo(host, port, pin, relay, id, forceRelay); }
        onRaiseSessionRequested: function(index) { root.raiseSession(index); }
        onCloseSessionRequested: function(index) { root.closeSessionAt(index); }
    }
}
