#include <QCommandLineParser>
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QMenu>
#include <QQuickWindow>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QThread>
#include <QVariant>
#include <QWKQuick/qwkquickglobal.h>

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "connect_args.h"
#include "elevation.h"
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

QString instanceDataPath() {
    // The lock is machine/session state, not user data that should roam.
    QString path = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (path.isEmpty()) {
        const QByteArray userKey = QCryptographicHash::hash(QDir::homePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
        path = QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("remoteflash-") + QString::fromLatin1(userKey));
    }
    QDir().mkpath(path);
    return path;
}

QString instanceLockPath() {
    return QDir(instanceDataPath()).absoluteFilePath(QStringLiteral("control-center.lock"));
}

QString instanceServerName(const QString& lockPath) {
    const QByteArray digest = QCryptographicHash::hash(lockPath.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QStringLiteral("remoteflash-control-") + QString::fromLatin1(digest);
}

void activateWindow(QQuickWindow* window) {
    if (!window)
        return;
    if (window->visibility() == QWindow::Minimized)
        window->showNormal();
    else
        window->setVisible(true);
    window->raise();
    window->requestActivate();
#ifdef Q_OS_WIN
    // requestActivate() is intentionally conservative on Windows. The second
    // instance is the foreground process when the user launches it and calls
    // AllowSetForegroundWindow() for us before exiting, so this final native
    // step is allowed to bring the existing control center forward.
    if (HWND hwnd = reinterpret_cast<HWND>(window->winId()))
        SetForegroundWindow(hwnd);
#endif
}

QByteArray activationMessage(const QStringList& arguments) {
    QJsonArray jsonArgs;
    for (const QString& argument : arguments.mid(1))
        jsonArgs.append(argument);
    QJsonObject object;
    object.insert(QStringLiteral("args"), jsonArgs);
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

bool notifyExistingInstance(const QString& serverName, const QStringList& arguments, qint64 ownerPid) {
#ifdef Q_OS_WIN
    if (ownerPid > 0)
        AllowSetForegroundWindow(static_cast<DWORD>(ownerPid));
#endif

    QLocalSocket socket;
    bool connected = false;
    for (int attempt = 0; attempt < 30 && !connected; ++attempt) {
        socket.connectToServer(serverName);
        connected = socket.waitForConnected(150);
        if (!connected) {
            socket.abort();
            QThread::msleep(100);
        }
    }
    if (!connected)
        return false;

#ifdef Q_OS_WIN
    // Retry once immediately before the handoff: the user may have changed
    // foreground focus while the first instance was still starting up.
    if (ownerPid > 0)
        AllowSetForegroundWindow(static_cast<DWORD>(ownerPid));
#endif

    socket.write(activationMessage(arguments));
    if (!socket.waitForBytesWritten(1000))
        return false;
    return socket.waitForReadyRead(1000);
}

void processActivationPayload(const QByteArray& payload, QQuickWindow* window) {
    activateWindow(window);

    const QJsonDocument document = QJsonDocument::fromJson(payload);
    if (!document.isObject())
        return;

    QStringList argv{QCoreApplication::applicationFilePath()};
    const QJsonArray jsonArgs = document.object().value(QStringLiteral("args")).toArray();
    for (const QJsonValue& argument : jsonArgs)
        argv.append(argument.toString());

    QCommandLineParser parser;
    remoteflashcli::addConnectOptions(parser);
    if (!parser.parse(argv))
        return;
    const remoteflashcli::ConnectArgs args = remoteflashcli::connectArgsFrom(parser);
    if (!args.passwordProvided || args.password.size() < 4 || args.password.size() > 32)
        return;

    QMetaObject::invokeMethod(window, "connectFromCli", Qt::QueuedConnection,
                              Q_ARG(QVariant, args.host),
                              Q_ARG(QVariant, args.port),
                              Q_ARG(QVariant, args.password),
                              Q_ARG(QVariant, args.relay),
                              Q_ARG(QVariant, args.id),
                              Q_ARG(QVariant, args.forceRelay));
}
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

    const QString lockPath = instanceLockPath();
    const QString serverName = instanceServerName(lockPath);
    QLockFile instanceLock(lockPath);
    // Long-lived protection must not use the default 30-second age-based
    // stale heuristic; dead-owner detection still uses the recorded PID.
    instanceLock.setStaleLockTime(0);
    bool primaryInstance = instanceLock.tryLock(100);
    if (!primaryInstance) {
        qint64 ownerPid = 0;
        QString hostName;
        QString applicationName;
        instanceLock.getLockInfo(&ownerPid, &hostName, &applicationName);
        if (notifyExistingInstance(serverName, QCoreApplication::arguments(), ownerPid)) {
            remoteflash::log::info("control center already running; activation forwarded");
            return 0;
        }

        // The owner may have been in the middle of exiting: its IPC server is
        // already gone while the lock is released only at process teardown.
        // Give that transition a short window before giving up, so a launch
        // during shutdown still ends with one usable control center.
        for (int attempt = 0; attempt < 20 && !primaryInstance; ++attempt) {
            QThread::msleep(100);
            primaryInstance = instanceLock.tryLock(0);
        }
        if (!primaryInstance) {
            remoteflash::log::info("control center already running; existing instance did not answer");
            return 0;
        }
    }

    // Only the surviving primary process touches the shared control-center log.
    remoteflash::log::init("control");
    remoteflash::installQtLogHandler();

    // An elevated relaunch (UAC, triggered by the service-mode share switch)
    // must be able to take over before this instance exits.
    remoteflash::elevation::setInstanceLockReleaser([&instanceLock] { instanceLock.unlock(); });

    QCommandLineParser parser;
    parser.addHelpOption();
    remoteflashcli::addConnectOptions(parser);
    QCommandLineOption startSharingOption(
        QStringLiteral("start-sharing"),
        QStringLiteral("Start sharing on launch (used by the elevated relaunch)."));
    startSharingOption.setFlags(QCommandLineOption::HiddenFromHelp);
    parser.addOption(startSharingOption);
    parser.process(app);
    const remoteflashcli::ConnectArgs args = remoteflashcli::connectArgsFrom(parser);
    if (args.passwordProvided && (args.password.size() < 4 || args.password.size() > 32))
        parser.showHelp(2);
    // The QML share switch reads this before the window is shown, so the
    // elevated instance starts sharing exactly like a user click would.
    if (parser.isSet(startSharingOption)) {
        QSettings settings;
        settings.setValue(QStringLiteral("remoteflash/savedAllowRemote"), true);
        settings.sync();
    }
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

    // The lock above is the single-instance guarantee; this local server only
    // carries the "show yourself" notification (plus any connection CLI args)
    // from later launches back to the first instance.
    QLocalServer::removeServer(serverName);
    QLocalServer ipcServer;
    ipcServer.setSocketOptions(QLocalServer::UserAccessOption);
    if (!ipcServer.listen(serverName)) {
        remoteflash::log::warn("single-instance activation listener failed: %s",
                               ipcServer.errorString().toUtf8().constData());
    } else {
        QObject::connect(&ipcServer, &QLocalServer::newConnection, &app, [&ipcServer, window] {
            while (ipcServer.hasPendingConnections()) {
                QLocalSocket* socket = ipcServer.nextPendingConnection();
                auto buffer = std::make_shared<QByteArray>();
                QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
                QObject::connect(socket, &QLocalSocket::readyRead, socket, [socket, buffer, window] {
                    buffer->append(socket->readAll());
                    const int end = buffer->indexOf('\n');
                    if (end < 0)
                        return;
                    processActivationPayload(buffer->left(end), window);
                    socket->write("ok\n");
                    socket->flush();
                    socket->disconnectFromServer();
                });
            }
        });
    }

    CloseToTrayFilter closeFilter(window);
    if (window)
        window->installEventFilter(&closeFilter);

    return app.exec();
}
