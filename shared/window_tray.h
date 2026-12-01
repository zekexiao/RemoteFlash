#pragma once

#include <QAction>
#include <QApplication>
#include <QIcon>
#include <QMenu>
#include <QQuickWindow>
#include <QSystemTrayIcon>

namespace remoteflash {

class WindowTray {
public:
    WindowTray(QApplication& app, QQuickWindow* window, const QString& toolTip)
        : tray_(QIcon(QStringLiteral(":/icons/appicon.png"))) {
        QApplication::setWindowIcon(tray_.icon());

        auto* toggleAction = menu_.addAction(QStringLiteral("\u663e\u793a/\u9690\u85cf\u7a97\u53e3"));
        auto* quitAction = menu_.addAction(QStringLiteral("\u9000\u51fa"));
        QObject::connect(quitAction, &QAction::triggered, &app, &QCoreApplication::quit);
        if (window) {
            const auto toggleWindow = [window] {
                window->setVisible(!window->isVisible());
                if (window->isVisible())
                    window->requestActivate();
            };
            QObject::connect(toggleAction, &QAction::triggered, window, toggleWindow);
            QObject::connect(&tray_, &QSystemTrayIcon::activated, window,
                             [toggleWindow](QSystemTrayIcon::ActivationReason reason) {
                                 if (reason == QSystemTrayIcon::Trigger)
                                     toggleWindow();
                             });
        }
        tray_.setContextMenu(&menu_);
        tray_.setToolTip(toolTip);
        tray_.show();
    }

private:
    QMenu menu_;
    QSystemTrayIcon tray_;
};

}  // namespace remoteflash
