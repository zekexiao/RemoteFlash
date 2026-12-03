import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Connect settings: default port, relay server/key and forced-relay mode.
SettingsSection {
    id: section

    property var settings  // persisted Settings object

    readonly property bool dirty:
        intFrom(clientPortField.text, -1) !== settings.savedClientPort
        || relayField.text.trim() !== settings.savedRelay
        || relayKeyField.text !== settings.relayKey()
        || forceRelayBox.checked !== settings.savedForceRelay

    title: "连接"
    subtitle: "本机作为控制端连接其他设备"

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    function load() {
        clientPortField.text = String(settings.savedClientPort);
        relayField.text = settings.savedRelay;
        relayKeyField.text = settings.relayKey();
        forceRelayBox.checked = settings.savedForceRelay;
    }

    function commit() {
        settings.savedClientPort = intFrom(clientPortField.text, 47800);
        settings.savedRelay = relayField.text.trim();
        settings.setRelayKey(relayKeyField.text);
        settings.savedForceRelay = forceRelayBox.checked;
    }

    FormRow {
        label: "默认端口"
        GeistField {
            id: clientPortField
            Layout.preferredWidth: 88
            inputMethodHints: Qt.ImhDigitsOnly
            validator: IntValidator { bottom: 1; top: 65535 }
            font.family: "Consolas"
            implicitHeight: 34
        }
    }

    FormRow {
        label: "中继服务器"
        labelSub: "跨网络时需要"
        GeistField {
            id: relayField
            Layout.fillWidth: true
            hint: "可选，主机名或 IP"
            font.family: "Consolas"
            selectByMouse: true
            implicitHeight: 34
        }
    }

    FormRow {
        label: "中继密钥"
        labelSub: "中继启用访问密钥时填写"
        GeistField {
            id: relayKeyField
            Layout.fillWidth: true
            hint: "留空表示中继不校验密钥"
            echoMode: TextInput.Password
            font.family: "Consolas"
            selectByMouse: true
            implicitHeight: 34
        }
    }

    FormRow {
        label: ""
        last: true

        ColumnLayout {
            spacing: 2

            CheckBox {
                id: forceRelayBox
                text: "强制中继模式"
                font.pixelSize: 13
                padding: 0
            }

            Text {
                text: "所有流量经中继转发，不尝试直连和打洞"
                color: Geist.inkTertiary
                font.pixelSize: 10
                leftPadding: 26
            }
        }
    }
}
