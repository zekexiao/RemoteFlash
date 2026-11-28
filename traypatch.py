import io

p = 'client/main.cpp'
t = io.open(p, encoding='utf-8').read()

old = '''#include <QCommandLineParser>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>'''
new = '''#include <QCommandLineParser>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QMenu>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSystemTrayIcon>'''
assert t.count(old) == 1, 'includes'
t = t.replace(old, new)

old = '''    engine.loadFromModule("remoteflash", "SessionWindow");
    return app.exec();
}'''
new = '''    engine.loadFromModule("remoteflash", "SessionWindow");
    if (engine.rootObjects().isEmpty())
        return 1;

    // System tray: left click toggles the session window, the menu offers the
    // same explicitly plus quit. Closing the window still ends the process
    // (one process per session), so the tray never outlives its window.
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    const QIcon icon(QStringLiteral(":/icons/appicon.png"));
    app.setWindowIcon(icon);

    QSystemTrayIcon tray(icon);
    QMenu trayMenu;
    QAction* toggleAction = trayMenu.addAction(QStringLiteral("显示/隐藏窗口"));
    QAction* quitAction = trayMenu.addAction(QStringLiteral("退出"));
    tray.setContextMenu(&trayMenu);
    tray.setToolTip(QStringLiteral("remoteflash - %1").arg(target));

    auto toggleWindow = [window] {
        if (!window)
            return;
        window->setVisible(!window->isVisible());
        if (window->isVisible())
            window->requestActivate();
    };
    QObject::connect(&tray, &QSystemTrayIcon::activated, &app,
                     [toggleWindow](QSystemTrayIcon::ActivationReason reason) {
                         if (reason == QSystemTrayIcon::Trigger)
                             toggleWindow();
                     });
    QObject::connect(toggleAction, &QAction::triggered, &app, toggleWindow);
    QObject::connect(quitAction, &QAction::triggered, &app, [] {
        QCoreApplication::quit();
    });
    tray.show();

    return app.exec();
}'''
assert t.count(old) == 1, 'tail'
t = t.replace(old, new)

io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('main.cpp ok')
