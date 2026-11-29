#include <QCommandLineParser>
#include <QApplication>
#include <QMenu>
#include <QQuickWindow>
#include <QSystemTrayIcon>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QWKQuick/qwkquickglobal.h>

#include "connect_args.h"
#include "qt_log.h"
#include "remoteflash/log.h"

namespace {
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
int main(int argc, char* argv[]) {
    // Frameless + fractional display scaling: without these the native window
    // is created with logical sizes interpreted as physical pixels while the
    // scene graph still scales rendering by devicePixelRatio - the content
    // comes out 1.5x zoomed and clipped (see the QWindowKit QML example,
    // which sets exactly these two).
    qputenv("QT_QPA_DISABLE_REDIRECTION_SURFACE", "1");
    QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("remoteflash"));
    QCoreApplication::setOrganizationName(QStringLiteral("remoteflash"));
    QQuickStyle::setStyle(QStringLiteral("Material"));
    remoteflash::log::init("control");
    remoteflash::installQtLogHandler();

    QCommandLineParser parser;
    parser.addHelpOption();
    remoteflashcli::addConnectOptions(parser);
    parser.process(app);
    const remoteflashcli::ConnectArgs args = remoteflashcli::connectArgsFrom(parser);
    if (args.passwordProvided && (args.password.size() < 4 || args.password.size() > 32))
        parser.showHelp(2);
    const QString initialHost = (args.passwordProvided || args.hostProvided) ? args.host : QString();

    QQmlApplicationEngine engine;
    QWK::registerTypes(&engine);
    engine.addImportPath(QLibraryInfo::path(QLibraryInfo::QmlImportsPath));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.setInitialProperties({
        {QStringLiteral("initialHost"), initialHost},
        {QStringLiteral("initialPort"), args.port},
        {QStringLiteral("initialPassword"), args.password},
        {QStringLiteral("initialRelay"), args.relay},
        {QStringLiteral("initialId"), args.id},
        {QStringLiteral("initialForceRelay"), args.forceRelay},
        {QStringLiteral("autoConnect"), args.passwordProvided},
    });
    engine.loadFromModule("remoteflashmain", "Main");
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
}
