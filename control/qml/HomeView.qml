import QtQuick
import remoteflashmain

// Home page: the share-this-machine card and the connect-to-remote card, side
// by side. Both cards own their local UI state; the page only forwards their
// user intent to the shell.
Item {
    id: view

    required property var backend      // HostProcess
    required property var settings     // persisted Settings object
    required property var history      // DeviceModel

    property string initialTarget: ""
    property string initialPassword: ""

    signal connectRequested(string target, string password)
    signal copyRequested(string text)
    // "Add to device management" from a recent-connection row: the connection
    // is already recorded by the session; this marks it as a saved device.
    signal manageRequested(string target, bool isId)

    // The shell owns the "ID needs a relay" validation; it reports back here.
    function showConnectError(message) {
        connectCard.showError(message);
    }

    Row {
        anchors.fill: parent
        anchors.margins: 22
        anchors.leftMargin: 22 + 190
        spacing: 18

        ShareCard {
            id: shareCard
            // Manual proportional sizing: Qt Quick Layouts treat implicit
            // widths as minimums, and the credential rows' large mono text
            // makes the share card's implicit width large enough to push the
            // connect card out of the window. Width bindings are exact.
            width: Math.floor((parent.width - parent.spacing) * 0.55)
            height: parent.height
            backend: view.backend
            settings: view.settings
            onCopyRequested: function(text) { view.copyRequested(text); }
        }

        ConnectCard {
            id: connectCard
            width: parent.width - parent.spacing - shareCard.width
            height: parent.height
            history: view.history
            initialTarget: view.initialTarget
            initialPassword: view.initialPassword
            onConnectRequested: function(target, password) { view.connectRequested(target, password); }
            onManageRequested: function(target, isId) { view.manageRequested(target, isId); }
        }
    }
}
