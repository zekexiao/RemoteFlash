import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Optional account control plane: login state, host enrollment and the
// devices registered to the account. Fields are not part of the settings
// dirty state; login is an explicit action.
SettingsSection {
    id: section

    property var account   // AccountClient
    property var backend   // HostProcess

    title: "账号（可选）"
    subtitle: "登录后由账号服务器签发设备证书和会话票据；不登录仍可用中继密钥连接"

    function load() {
        accountServerField.text = account.server;
        accountEmailField.text = account.email;
    }

    FormRow {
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
        label: "密码"
        GeistField {
            id: accountPasswordField
            Layout.fillWidth: true
            echoMode: TextInput.Password
            implicitHeight: 34
        }
    }

    FormRow {
        label: ""
        last: true

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 8

            RowLayout {
                spacing: 8

                GeistButton {
                    text: section.account.signedIn ? "重新登录" : "登录"
                    implicitHeight: 34
                    implicitWidth: 96
                    onClicked: section.account.login(accountServerField.text, accountEmailField.text,
                                                     accountPasswordField.text)
                }

                GeistButton {
                    text: "退出登录"
                    visible: section.account.signedIn
                    implicitHeight: 34
                    implicitWidth: 96
                    onClicked: section.account.logout()
                }

                GeistButton {
                    text: "注册本机共享"
                    visible: section.account.signedIn
                    implicitHeight: 34
                    implicitWidth: 120
                    onClicked: {
                        const id = section.account.enrollHost("我的电脑");
                        if (id.length > 0 && section.backend.running)
                            accountStatus.text = "设备已注册，请关闭再开启共享以加载证书";
                    }
                }

                Item { Layout.fillWidth: true }
            }

            Text {
                id: accountStatus
                text: section.account.status
                color: Geist.inkTertiary
                font.pixelSize: 11
            }

            Text {
                visible: section.account.signedIn
                text: "套餐：" + (section.account.plan.length > 0 ? section.account.plan : "free")
                      + (section.account.accountDeviceId.length > 0 ? "  ·  本机设备 " + section.account.accountDeviceId : "")
                color: Geist.inkTertiary
                font.pixelSize: 11
            }

            Repeater {
                model: section.account.devices
                delegate: Text {
                    required property var modelData
                    text: modelData["deviceId"] + "  " + modelData["name"]
                    color: Geist.ink
                    font.pixelSize: 12
                    font.family: "Consolas"
                }
            }

            GeistButton {
                text: "刷新设备列表"
                visible: section.account.signedIn
                implicitHeight: 30
                implicitWidth: 120
                onClicked: section.account.refreshDevices()
            }
        }
    }
}
