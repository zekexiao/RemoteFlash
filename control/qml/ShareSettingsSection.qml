import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Share settings: the capture/encode parameters and the two password policies.
SettingsSection {
    id: section

    property var settings  // persisted Settings object
    property var backend   // HostProcess (live password updates)

    property bool permPasswordHidden: true

    readonly property bool dirty:
        intFrom(hostPortField.text, -1) !== settings.savedHostPort
        || intFrom(fpsField.text, -1) !== settings.savedFps
        || intFrom(bitrateField.text, -1) !== settings.savedBitrate
        || intFrom(monitorField.text, -1) !== settings.savedMonitor
        || codecBox.currentIndex !== settings.savedCodecIndex
        || chromaBox.currentIndex !== settings.savedChromaIndex
        || adaptiveBox.checked !== settings.savedAdaptive
        || permPasswordField.text !== settings.permanentPassword()
        || tempModeBox.currentIndex !== Math.max(0, Math.min(1, settings.savedTempPasswordMode))

    title: "共享"
    subtitle: "本机作为被控端的采集与编码参数"

    function intFrom(text, fallback) {
        const n = parseInt(text, 10);
        return isNaN(n) ? fallback : n;
    }

    function load() {
        hostPortField.text = String(settings.savedHostPort);
        fpsField.text = String(settings.savedFps);
        bitrateField.text = String(settings.savedBitrate);
        monitorField.text = String(settings.savedMonitor);
        codecBox.currentIndex = settings.savedCodecIndex;
        chromaBox.currentIndex = settings.savedChromaIndex;
        adaptiveBox.checked = settings.savedAdaptive;
        permPasswordField.text = settings.permanentPassword();
        tempModeBox.currentIndex = Math.max(0, Math.min(1, settings.savedTempPasswordMode));
    }

    function commit() {
        settings.savedHostPort = intFrom(hostPortField.text, 47800);
        settings.savedFps = intFrom(fpsField.text, 144);
        settings.savedBitrate = intFrom(bitrateField.text, 30);
        settings.savedMonitor = intFrom(monitorField.text, 0);
        settings.savedCodecIndex = codecBox.currentIndex;
        settings.savedChromaIndex = chromaBox.currentIndex;
        settings.savedAdaptive = adaptiveBox.checked;

        const perm = permPasswordField.text;
        if ((perm.length === 0 || perm.length >= 4) && perm !== settings.permanentPassword()) {
            settings.setPermanentPassword(perm);
            backend.setPermanentPasswordLive(perm);
        }
        if (tempModeBox.currentIndex !== settings.savedTempPasswordMode) {
            settings.savedTempPasswordMode = tempModeBox.currentIndex;
            backend.setTempPasswordModeLive(tempModeBox.currentIndex);
        }
    }

    function resetVisibility() {
        permPasswordHidden = true;
    }

    FormRow {
        label: "长期密码"
        RowLayout {
            spacing: 6

            GeistField {
                id: permPasswordField
                Layout.fillWidth: true
                hint: "4-32 个字符，留空则不启用"
                font.family: "Consolas"
                maximumLength: 32
                echoMode: section.permPasswordHidden ? TextInput.Password : TextInput.Normal
                selectByMouse: true
                implicitHeight: 34
            }

            IconButton {
                iconSource: section.permPasswordHidden ? "icons/icon-eye-off.svg" : "icons/icon-eye.svg"
                onClicked: section.permPasswordHidden = !section.permPasswordHidden
            }
        }
    }

    FormRow {
        label: "临时密码"
        labelSub: "自动更新"

        ColumnLayout {
            spacing: 4

            GeistComboBox {
                id: tempModeBox
                Layout.fillWidth: true
                implicitHeight: 34
                font.pixelSize: 13
                model: ["连接成功后更新", "每天更新"]
            }

            Text {
                text: tempModeBox.currentIndex === 1 ? "当天内可重复连接，跨天后自动更新" : "首次成功连接后自动更新"
                color: Geist.inkTertiary
                font.pixelSize: 10
            }
        }
    }

    FormRow {
        label: "端口"
        GeistField {
            id: hostPortField
            Layout.preferredWidth: 88
            enabled: !section.backend.running
            inputMethodHints: Qt.ImhDigitsOnly
            validator: IntValidator { bottom: 1; top: 65535 }
            font.family: "Consolas"
            implicitHeight: 34
        }
    }

    FormRow {
        label: "帧率上限"
        RowLayout {
            spacing: 8

            GeistField {
                id: fpsField
                Layout.preferredWidth: 88
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator { bottom: 1; top: 1000 }
                font.family: "Consolas"
                implicitHeight: 34
            }

            Text { text: "fps"; color: Geist.inkTertiary; font.pixelSize: 13 }
        }
    }

    FormRow {
        label: "码率上限"
        RowLayout {
            spacing: 8

            GeistField {
                id: bitrateField
                Layout.preferredWidth: 88
                inputMethodHints: Qt.ImhDigitsOnly
                validator: IntValidator { bottom: 1; top: 500 }
                font.family: "Consolas"
                implicitHeight: 34
            }

            Text { text: "Mbps"; color: Geist.inkTertiary; font.pixelSize: 13 }
        }
    }

    FormRow {
        label: "编码"
        GeistComboBox {
            id: codecBox
            Layout.fillWidth: true
            implicitHeight: 34
            font.pixelSize: 13
            model: ["HEVC（推荐）", "H.264"]
        }
    }

    FormRow {
        label: "色彩"
        ColumnLayout {
            spacing: 2

            GeistComboBox {
                id: chromaBox
                Layout.fillWidth: true
                implicitHeight: 34
                font.pixelSize: 13
                model: ["4:2:0（推荐）", "4:4:4（彩色细节）", "灰度（省码率）"]
            }

            Text {
                text: "4:4:4 保留彩色文字和细线，客户端走软件解码；灰度在主机去色，码率更低"
                color: Geist.inkTertiary
                font.pixelSize: 10
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
        }
    }

    FormRow {
        label: "显示器编号"
        GeistField {
            id: monitorField
            Layout.preferredWidth: 88
            inputMethodHints: Qt.ImhDigitsOnly
            validator: IntValidator { bottom: 0; top: 64 }
            font.family: "Consolas"
            implicitHeight: 34
        }
    }

    FormRow {
        label: ""
        last: true

        ColumnLayout {
            spacing: 2

            CheckBox {
                id: adaptiveBox
                text: "自适应码率和帧率"
                font.pixelSize: 13
                padding: 0
            }

            Text {
                text: "按网络状况自动调节，弱网保流畅（推荐）"
                color: Geist.inkTertiary
                font.pixelSize: 10
                leftPadding: 26
            }
        }
    }
}
