import QtQuick
import QtQuick.Layouts
import remoteflashmain

// Settings page: single-column grouped row forms (share / connect / account /
// logs). Values load from the persisted Settings object when the page opens;
// edits stay in the sections until the footer saves them. Cancel reloads the
// persisted values, and leaving the page discards edits. The account card
// owns its enable switch and applies it immediately; its server/email fields
// still follow the page's save/cancel rules.
Item {
    id: view

    required property var settings  // persisted Settings object
    required property var backend   // HostProcess
    required property var account   // AccountClient

    readonly property bool dirty: shareSection.dirty || connectSection.dirty || accountSection.dirty
    property string savedMessage: ""

    Timer {
        id: saveTimer
        interval: 3000
        onTriggered: view.savedMessage = ""
    }

    function loadValues() {
        shareSection.load();
        connectSection.load();
        accountSection.load();
    }

    function save() {
        shareSection.commit();
        connectSection.commit();
        accountSection.commit();
        backend.applyConfig(settings.savedHostPort, settings.savedFps, settings.savedBitrate,
                            settings.savedCodecIndex === 0 ? "hevc" : "h264", settings.chromaName(),
                            settings.savedMonitor, settings.savedAdaptive, settings.permanentPassword(),
                            settings.savedRelay, settings.relayKey(), settings.savedForceRelay,
                            settings.savedTempPasswordMode);
        shareSection.resetVisibility();
        loadValues();  // normalize fields to the values that were persisted
        savedMessage = "设置已保存";
        saveTimer.restart();
    }

    function cancel() {
        shareSection.resetVisibility();
        loadValues();
        savedMessage = "";
    }

    Flickable {
        anchors.top: parent.top
        anchors.bottom: actionBar.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 190
        contentWidth: width
        contentHeight: column.implicitHeight + 44
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        ColumnLayout {
            id: column
            x: 22
            y: 22
            width: Math.min(parent ? parent.width - 44 : 560, 560)
            spacing: 16

            Text {
                text: "设置"
                color: Geist.ink
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }

            ShareSettingsSection {
                id: shareSection
                Layout.fillWidth: true
                settings: view.settings
                backend: view.backend
            }

            ConnectSettingsSection {
                id: connectSection
                Layout.fillWidth: true
                settings: view.settings
            }

            AccountSettingsSection {
                id: accountSection
                Layout.fillWidth: true
                account: view.account
                backend: view.backend
            }

            LogSettingsSection {
                Layout.fillWidth: true
            }

            Item { height: 4 }
        }
    }

    // ---- action bar: pinned to the bottom so save/cancel stay visible
    // while the form scrolls.
    Rectangle {
        id: actionBar

        anchors.left: parent.left
        anchors.leftMargin: 190
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 58
        color: "#ffffff"

        Rectangle {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: 1
            color: Geist.line
        }

        Item {
            x: 22
            width: Math.min(actionBar.width - 44, 560)
            height: 34
            anchors.verticalCenter: parent.verticalCenter

            Text {
                anchors.left: parent.left
                anchors.right: buttonRow.left
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                text: view.dirty ? "有未保存的更改" : view.savedMessage
                color: view.dirty ? Geist.inkTertiary : Geist.successText
                font.pixelSize: 11
                elide: Text.ElideRight
                visible: text.length > 0
            }

            Row {
                id: buttonRow
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8

                GeistButton {
                    text: "取消"
                    implicitWidth: 76
                    implicitHeight: 34
                    font.pixelSize: 13
                    enabled: view.dirty
                    onClicked: view.cancel()
                }

                GeistButton {
                    text: "保存"
                    primary: true
                    implicitWidth: 76
                    implicitHeight: 34
                    font.pixelSize: 13
                    enabled: view.dirty
                    onClicked: view.save()
                }
            }
        }
    }
}
