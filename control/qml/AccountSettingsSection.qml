import QtQuick
import QtQuick.Layouts
import remoteflashmain

// "My account" settings card. The account control plane is optional, so the
// card always leads with the enable switch and only shows the login form (or
// the signed-in summary) while the feature is on. The switch applies
// immediately; the server and email follow the page's save/cancel rules, and
// login, logout and enrollment are explicit actions.
SettingsSection {
    id: section

    property var account   // AccountClient
    property var backend   // HostProcess

    readonly property bool dirty: account.enabled && !account.signedIn
                                  && (accountServerField.text.trim() !== account.server
                                      || accountEmailField.text.trim() !== account.email)

    title: "我的账号"
    subtitle: "可选。启用后可登录账号服务器，注册本机共享并按设备 ID 申请会话票据"

    function load() {
        accountServerField.text = account.server;
        accountEmailField.text = account.email;
        accountPasswordField.text = "";
    }

    function commit() {
        if (!account.enabled || account.signedIn)
            return;
        account.server = accountServerField.text.trim();
        account.email = accountEmailField.text.trim();
    }

    FormRow {
        label: "启用账号功能"
        labelSub: "关闭后不再申请会话票据"
        last: !section.account.enabled

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Text {
                Layout.fillWidth: true
                text: section.account.enabled ? "已启用，登录后自动使用账号连接" : "使用中继密钥或共享密码直接连接"
                color: Geist.inkTertiary
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }

            GeistSwitch {
                checked: section.account.enabled
                onToggled: section.account.enabled = !section.account.enabled
            }
        }
    }

    // ---- signed out: login form
    FormRow {
        visible: section.account.enabled && !section.account.signedIn
        label: "账号服务器"

        GeistField {
            id: accountServerField
            Layout.fillWidth: true
            hint: "https://account.example.com"
            font.family: "Consolas"
            selectByMouse: true
            implicitHeight: 34
        }
    }

    FormRow {
        visible: section.account.enabled && !section.account.signedIn
        label: "邮箱"

        GeistField {
            id: accountEmailField
            Layout.fillWidth: true
            hint: "you@example.com"
            selectByMouse: true
            implicitHeight: 34
        }
    }

    FormRow {
        visible: section.account.enabled && !section.account.signedIn
        label: "密码"

        GeistField {
            id: accountPasswordField
            Layout.fillWidth: true
            echoMode: TextInput.Password
            implicitHeight: 34
            onAccepted: section.account.login(accountServerField.text, accountEmailField.text,
                                              accountPasswordField.text)
        }
    }

    FormRow {
        visible: section.account.enabled && !section.account.signedIn
        label: ""
        last: true

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 8

            RowLayout {
                spacing: 8

                GeistButton {
                    id: accountLoginButton
                    text: "登录"
                    implicitHeight: 34
                    implicitWidth: 96
                    onClicked: section.account.login(accountServerField.text, accountEmailField.text,
                                                     accountPasswordField.text)
                }

                Item { Layout.fillWidth: true }
            }

            Text {
                text: section.account.status
                color: Geist.inkTertiary
                font.pixelSize: 11
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                visible: text.length > 0
            }
        }
    }

    // ---- signed in: account summary and registered devices
    FormRow {
        visible: section.account.enabled && section.account.signedIn
        label: "账号"

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1

                    Text {
                        text: section.account.email.length > 0 ? section.account.email : "已登录"
                        color: Geist.ink
                        font.pixelSize: 13
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }

                    Text {
                        text: "套餐 " + (section.account.plan.length > 0 ? section.account.plan : "free")
                        color: Geist.inkTertiary
                        font.pixelSize: 11
                    }
                }

                GeistButton {
                    text: "退出登录"
                    implicitHeight: 30
                    implicitWidth: 88
                    onClicked: section.account.logout()
                }
            }

            Text {
                text: section.account.status
                color: Geist.inkTertiary
                font.pixelSize: 11
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                visible: text.length > 0
            }
        }
    }

    FormRow {
        visible: section.account.enabled && section.account.signedIn
        label: "本机设备"
        labelSub: "共享主机"
        last: section.account.devices.length === 0

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: section.account.accountDeviceId.length > 0 ? section.account.accountDeviceId : "尚未注册"
                    color: section.account.accountDeviceId.length > 0 ? Geist.ink : Geist.inkTertiary
                    font.pixelSize: 12
                    font.family: "Consolas"
                    elide: Text.ElideRight
                }

                GeistButton {
                    text: section.account.accountDeviceId.length > 0 ? "重新注册" : "注册本机共享"
                    implicitHeight: 30
                    implicitWidth: 112
                    onClicked: section.account.enrollHost("我的电脑")
                }

                GeistButton {
                    text: "刷新设备"
                    implicitHeight: 30
                    implicitWidth: 88
                    onClicked: section.account.refreshDevices()
                }
            }

            Text {
                visible: section.account.accountDeviceId.length > 0 && section.backend.running
                text: "已注册的设备会在下次开启共享时加载证书"
                color: Geist.inkTertiary
                font.pixelSize: 10
            }
        }
    }

    FormRow {
        visible: section.account.enabled && section.account.signedIn && section.account.devices.length > 0
        label: "我的设备"
        last: true

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 5

            Repeater {
                model: section.account.devices

                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8

                    Text {
                        text: modelData["deviceId"] + "  " + modelData["name"]
                        color: Geist.ink
                        font.pixelSize: 12
                        font.family: "Consolas"
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }

                    Text {
                        text: modelData["owner"] ? "本机" : (modelData["permission"] || "")
                        color: Geist.inkTertiary
                        font.pixelSize: 10
                    }
                }
            }
        }
    }
}
