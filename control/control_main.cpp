#include <QApplication>
#include <QCommandLineParser>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QQmlApplicationEngine>
#include <QThread>

#include <cstring>
#include <memory>

#include <QWKQuick/qwkquickglobal.h>

#include "close_to_tray_filter.h"
#include "connect_args.h"
#include "elevated_start.h"
#include "qt_log.h"
#include "remoteflash/log.h"
#include "single_instance.h"
#include "window_tray.h"

// remoteflash is the control center: a small management window with the sidebar
// (home/devices/settings, session list, relay status). It contains no video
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

    // Elevated one-shot helper (see elevated_start.h): no window, no singleton,
    // just hand the persisted host configuration to the service and exit.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--elevated-start") == 0) {
            remoteflash::log::init("control");
            return runElevatedStart();
        }
    }

    const QString lockPath = remoteflash::control::instanceLockPath();
    const QString serverName = remoteflash::control::instanceServerName(lockPath);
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
        if (remoteflash::control::notifyExistingInstance(serverName, QCoreApplication::arguments(), ownerPid)) {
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
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
        Qt::QueuedConnection);
    engine.setInitialProperties({
        {QStringLiteral("initialHost"), initialHost},
        {QStringLiteral("initialPort"), args.port},
        {QStringLiteral("initialPassword"), args.password},
        {QStringLiteral("initialRelay"), args.relay},
        {QStringLiteral("initialRelayKey"), args.relayKey},
        {QStringLiteral("initialAccountTicket"), args.accountTicket},
        {QStringLiteral("initialId"), args.id},
        {QStringLiteral("initialForceRelay"), args.forceRelay},
        {QStringLiteral("autoConnect"), args.passwordProvided},
    });
    engine.loadFromModule("remoteflashmain", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());

    // quitOnLastWindowClosed off: the close button only hides (see filter),
    // and a hidden window must not end the app. Quit is the tray menu action.
    app.setQuitOnLastWindowClosed(false);
    remoteflash::WindowTray tray(app, window, QStringLiteral("remoteflash"));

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
                    remoteflash::control::processActivationPayload(buffer->left(end), window);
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
