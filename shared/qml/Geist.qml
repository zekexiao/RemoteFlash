pragma Singleton
import QtQuick

// Vercel Geist-inspired palette shared by the control center and the
// session-window overlay UI. The same source files in qml/shared/ are
// compiled into both the remoteflash and remoteflashmain QML modules.
QtObject {
    readonly property color ink: "#171717"
    readonly property color inkSecondary: "#666666"
    readonly property color inkTertiary: "#999999"
    readonly property color line: "#eaeaea"
    readonly property color lineHover: "#a3a3a3"
    readonly property color accent: "#0070f3"
    readonly property color danger: "#ee0000"
    readonly property color pageBg: "#fafafa"
    readonly property color success: "#2da44e"
    readonly property color successText: "#1a7f37"
    readonly property color successBg: "#dafbe1"
    readonly property color successLine: "#b4e2c1"
    readonly property color warning: "#e8a33d"
}
