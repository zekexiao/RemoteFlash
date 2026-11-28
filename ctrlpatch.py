import io

# --- host: exe icon only, console subsystem stays (its stdout is the interface) ---
p = 'host/CMakeLists.txt'
t = io.open(p, encoding='utf-8').read()
anchor = 'add_executable(remoteflash_host'
i = t.find(anchor)
assert i >= 0
j = t.find(')', i)
insert_at = j + 1
addition = '''
if(WIN32)
  target_sources(remoteflash_host PRIVATE resources.rc)
endif()
'''
if 'resources.rc' not in t:
    t = t[:insert_at] + addition + t[insert_at:]
io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('host cmake ok')

# --- control: icon + GUI subsystem + widgets ---
p = 'control/CMakeLists.txt'
t = io.open(p, encoding='utf-8').read()
t = t.replace('COMPONENTS Quick QuickControls2 Network', 'COMPONENTS Quick QuickControls2 Network Widgets')
old = '''qt_add_executable(remoteflash
  control_main.cpp
)'''
new = '''qt_add_executable(remoteflash
  control_main.cpp
  appicon.qrc
)
if(WIN32)
  set_target_properties(remoteflash PROPERTIES WIN32_EXECUTABLE TRUE)
  target_sources(remoteflash PRIVATE resources.rc)
endif()'''
assert t.count(old) == 1, 'control exe anchor'
t = t.replace(old, new)
t = t.replace('Qt6::QuickControls2 Qt6::Network)', 'Qt6::QuickControls2 Qt6::Network Qt6::Widgets)')
io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('control cmake ok')

# --- control_main.cpp: QApplication + tray with close-to-tray ---
p = 'control/control_main.cpp'
t = io.open(p, encoding='utf-8').read()
t = t.replace('#include <QGuiApplication>', '#include <QApplication>\n#include <QMenu>\n#include <QSystemTrayIcon>')
t = t.replace('QGuiApplication app(argc, argv);', 'QApplication app(argc, argv);')

# file-scope close filter before main()
old = '''// remoteflash is the control center: a small management window with the sidebar
// (home/history/settings, session list, relay status). It contains no video
// pipeline at all; connections are separate remoteflash_client processes.
int main(int argc, char* argv[]) {'''
new = '''namespace {
// Intercepts the window close button and redirects it to hide-to-tray: the
// control center owns the host backend process and is meant to keep running.
// The quit path is the tray menu.
class CloseToTrayFilter : public QObject {
public:
    explicit CloseToTrayFilter(QQuickWindow* w) : window(w) {}
    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (obj == window && ev->type() == QEvent::Close) {
            window->setVisible(false);
            return true;
        }
        return QObject::eventFilter(obj, ev);
    }

private:
    QQuickWindow* window;
};
} // namespace

// remoteflash is the control center: a small management window with the sidebar
// (home/history/settings, session list, relay status). It contains no video
// pipeline at all; connections are separate remoteflash_client processes.
int main(int argc, char* argv[]) {'''
assert t.count(old) == 1, 'filter anchor'
t = t.replace(old, new)

old = '''    engine.loadFromModule("remoteflashmain", "Main");
    return app.exec();
}'''
new = '''    engine.loadFromModule("remoteflashmain", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    const QIcon icon(QStringLiteral(":/icons/appicon.png"));
    app.setWindowIcon(icon);

    // quitOnLastWindowClosed off: the close button only hides (see filter),
    // and a hidden window must not end the app. Quit is the tray menu action.
    app.setQuitOnLastWindowClosed(false);

    QSystemTrayIcon tray(icon);
    QMenu trayMenu;
    QAction* toggleAction = trayMenu.addAction(QStringLiteral("显示/隐藏窗口"));
    QAction* quitAction = trayMenu.addAction(QStringLiteral("退出"));
    tray.setContextMenu(&trayMenu);
    tray.setToolTip(QStringLiteral("remoteflash"));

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

    CloseToTrayFilter closeFilter(window);
    if (window)
        window->installEventFilter(&closeFilter);

    return app.exec();
}'''
assert t.count(old) == 1, 'control tail'
t = t.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('control main ok')
