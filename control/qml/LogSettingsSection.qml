import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import remoteflashmain

// Log settings: where the per-process logs live, opening that folder and
// clearing files that are not held open by a running process.
SettingsSection {
    id: section

    title: "日志"
    subtitle: "各进程的运行日志，保留最近 7 天，过期自动删除"

    LogManager {
        id: logManager
    }

    FormRow {
        label: "日志目录"
        last: true

        ColumnLayout {
            spacing: 8

            Text {
                text: logManager.logDir
                color: Geist.inkTertiary
                font.pixelSize: 11
                font.family: "Consolas"
                elide: Text.ElideMiddle
                Layout.fillWidth: true
            }

            RowLayout {
                spacing: 8

                GeistButton {
                    text: "打开目录"
                    implicitHeight: 34
                    implicitWidth: 96
                    onClicked: logManager.openLogDir()
                }

                GeistButton {
                    text: "清除日志"
                    implicitHeight: 34
                    implicitWidth: 96
                    onClicked: {
                        const locked = logManager.clearLogs();
                        clearFeedback.text = locked === 0
                            ? "已清除全部日志文件"
                            : "已清除，" + locked + " 个文件正被运行中的进程占用";
                        feedbackTimer.restart();
                    }
                }

                Text {
                    id: clearFeedback
                    color: Geist.inkTertiary
                    font.pixelSize: 11
                    visible: text.length > 0
                }

                Timer {
                    id: feedbackTimer
                    interval: 4000
                    onTriggered: clearFeedback.text = ""
                }
            }
        }
    }
}
