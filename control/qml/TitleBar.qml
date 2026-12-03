import QtQuick
import QtQuick.Window
import QWindowKit 1.0
import remoteflashmain

// Custom titlebar for the frameless control-center window: icon, title and
// the min/max/close buttons registered with the QWindowKit agent so the
// native snap layouts, resize margins and system menu keep working.
Rectangle {
    id: bar

    required property var window  // the QQuickWindow being decorated
    required property var agent   // WindowAgent
    property string titleText: ""

    height: 44
    color: "#ffffff"

    Component.onCompleted: agent.setTitleBar(bar)

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Geist.line
    }

    Image {
        id: iconItem
        anchors.left: parent.left
        anchors.leftMargin: 14
        anchors.verticalCenter: parent.verticalCenter
        width: 20
        height: 20
        source: "qrc:/icons/appicon.png"
        fillMode: Image.PreserveAspectFit
        Component.onCompleted: bar.agent.setSystemButton(WindowAgent.WindowIcon, iconItem)
    }

    Text {
        anchors.left: iconItem.right
        anchors.leftMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        text: bar.titleText
        color: Geist.ink
        font.pixelSize: 13
        font.weight: Font.DemiBold
    }

    Row {
        anchors.top: parent.top
        anchors.right: parent.right
        height: parent.height
        spacing: 0

        TitleButton {
            id: minButton
            height: parent.height
            kind: "minimize"
            onClicked: bar.window.showMinimized()
            Component.onCompleted: bar.agent.setSystemButton(WindowAgent.Minimize, minButton)
        }

        TitleButton {
            id: maxButton
            height: parent.height
            kind: bar.window.visibility === Window.Maximized ? "restore" : "maximize"
            onClicked: {
                if (bar.window.visibility === Window.Maximized)
                    bar.window.showNormal();
                else
                    bar.window.showMaximized();
            }
            Component.onCompleted: bar.agent.setSystemButton(WindowAgent.Maximize, maxButton)
        }

        TitleButton {
            id: closeButton
            height: parent.height
            kind: "close"
            hoverColor: "#e81123"
            hoverTextColor: "#ffffff"
            onClicked: bar.window.close()
            Component.onCompleted: bar.agent.setSystemButton(WindowAgent.Close, closeButton)
        }
    }
}
