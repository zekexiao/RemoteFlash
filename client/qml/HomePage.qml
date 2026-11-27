import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: home

    property string initialHost: ""
    property int initialPort: 47800
    property string initialPin: ""

    signal connectRequested(string host, int port, string pin)

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 18

            ColumnLayout {
                spacing: 2

                Label {
                    text: "TypeFast"
                    color: "#eef4fb"
                    font.pixelSize: 24
                    font.weight: Font.Bold
                }

                Label {
                    text: "低延迟远程桌面"
                    color: "#8f9baa"
                    font.pixelSize: 12
                }
            }

            Item { Layout.fillWidth: true }

            TabBar {
                id: tabs
                Layout.preferredWidth: 260

                TabButton { text: "远程控制" }
                TabButton { text: "共享本机" }
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabs.currentIndex

            ControlPage {
                initialHost: home.initialHost
                initialPort: home.initialPort
                initialPin: home.initialPin
                onConnectRequested: function(host, port, pin) { home.connectRequested(host, port, pin); }
            }

            HostPage {
            }
        }
    }
}
