import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Controls.Material
import QWindowKit 1.0
import remoteflashmain

// Control-center window: frameless through QWindowKit, with a custom titlebar
// (icon, title, min/max/close) that the window agent drives with native
// behavior - drag, snap layouts, resize margins. Matches the upstream QML
// example: a plain Window (not ApplicationWindow, whose contentItem
// reparenting breaks the system-button geometry), buttons registered with
// the agent after creation. The close button goes through the normal close
// event, which the C++ side intercepts into hide-to-tray.
Window {
    id: root

    required property string initialHost
    required property int initialPort
    required property string initialPassword
    required property string initialRelay
    required property string initialRelayKey
    required property string initialAccountTicket
    required property string initialId
    required property bool initialForceRelay
    required property bool autoConnect

    width: 880
    height: 560
    minimumWidth: 760
    minimumHeight: 500
    visible: false
    color: "#fafafa"
    title: "remoteflash"

    Material.theme: Material.Light
    Material.accent: "#0070f3"
    Material.primary: "#171717"

    WindowAgent {
        id: windowAgent
    }

    // Used both for the initial command line and for connection arguments
    // forwarded by a later launch of the single-instance control center.
    function connectFromCli(host, port, password, relay, relayKey, accountTicket, id, forceRelay) {
        homePage.navigateTo("home");
        homePage.connectFromCli(host, port, password, relay, relayKey, accountTicket, id, forceRelay);
    }

    Component.onCompleted: {
        windowAgent.setup(root);
        x = Math.max(0, Screen.width / 2 - width / 2);
        y = Math.max(0, Screen.height / 2 - height / 2);
        visible = true;
        if (autoConnect)
            root.connectFromCli(initialHost, initialPort, initialPassword, initialRelay, initialRelayKey,
                                initialAccountTicket, initialId, initialForceRelay);
    }

    TitleBar {
        id: titleBar
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        window: root
        agent: windowAgent
        titleText: root.title
        z: 10
    }

    // ---- content ----
    Item {
        anchors.top: titleBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom

        ControlCenter {
            id: control
        }

        HomePage {
            id: homePage
            anchors.fill: parent
            control: control
            initialHost: root.initialHost
            initialPort: root.initialPort
            initialPassword: root.initialPassword
        }
    }
}
