#pragma once

#include <QAction>
#include <QApplication>
#include <QFont>
#include <QIcon>
#include <QMenu>
#include <QQuickWindow>
#include <QSystemTrayIcon>

namespace remoteflash {

// The tray menu is a QWidget popup, so it inherits neither the Geist palette
// nor the 38px control rhythm of the QML windows. Restyle it here to read as
// the same white card: hairline border, 8px radius, 14px ink text and taller,
// better-padded rows than the compact Win32 defaults.
inline void styleTrayMenu(QMenu& menu) {
    QFont font = menu.font();
    font.setPixelSize(14);
    menu.setFont(font);
    // Rounded corners need a transparent popup: otherwise the square window
    // corners paint the palette colour around the card.
    menu.setWindowFlags(menu.windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    menu.setAttribute(Qt::WA_TranslucentBackground);
    menu.setStyleSheet(QStringLiteral(R"(
        QMenu {
            background-color: #ffffff;
            border: 1px solid #eaeaea;
            border-radius: 8px;
            padding: 6px;
        }
        QMenu::item {
            color: #171717;
            background: transparent;
            border-radius: 6px;
            min-width: 140px;
            padding: 8px 22px 8px 12px;
            margin: 1px 0;
        }
        QMenu::item:selected {
            background-color: #f0f0f0;
        }
        QMenu::item:disabled {
            color: #999999;
        }
        QMenu::separator {
            height: 1px;
            background: #eaeaea;
            margin: 5px 8px;
        }
    )"));
}

class WindowTray {
public:
    WindowTray(QApplication& app, QQuickWindow* window, const QString& toolTip)
        : tray_(QIcon(QStringLiteral(":/icons/appicon.png"))) {
        QApplication::setWindowIcon(tray_.icon());
        styleTrayMenu(menu_);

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
