#include <QCommandLineParser>
#include <QApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>

#include <iostream>
#include <string>

#include "connect_args.h"
#include "qt_log.h"
#include "remoteflash/log.h"
#include "window_tray.h"

// remoteflash_client is a pure session process: one process per remote connection,
// spawned by the remoteflash control center (or by hand for scripting). The
// window closing ends the process. Isolating sessions this way means a
// decoder or driver crash only takes down its own window.
int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("remoteflash"));
    QCoreApplication::setOrganizationName(QStringLiteral("remoteflash"));
    QQuickStyle::setStyle(QStringLiteral("Material"));
    remoteflash::log::init("client");
    remoteflash::installQtLogHandler();

    QCommandLineParser parser;
    parser.addHelpOption();
    remoteflashcli::addConnectOptions(parser);
    parser.process(app);
    remoteflashcli::ConnectArgs args = remoteflashcli::connectArgsFrom(parser);
    if (parser.isSet(QStringLiteral("password-stdin"))) {
        std::string line;
        std::getline(std::cin, line);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        args.password = QString::fromUtf8(line.c_str(), static_cast<qsizetype>(line.size()));
    }
    // 4-32 chars: the 6-char rotating temporary password or a free-form permanent one.
    if (!args.passwordProvided || args.password.size() < 4 || args.password.size() > 32)
        parser.showHelp(2);

#ifdef Q_OS_WIN
    // The decoder shares the scene graph's D3D11 device for zero-copy rendering.
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
#endif

    const bool byId = !args.id.isEmpty();
    const QString target = byId ? args.id : args.host;

    QQmlApplicationEngine engine;
    engine.addImportPath(QLibraryInfo::path(QLibraryInfo::QmlImportsPath));
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
        Qt::QueuedConnection);
    engine.setInitialProperties({
        {QStringLiteral("target"), target},
        {QStringLiteral("skey"), (byId ? QStringLiteral("id:") : QStringLiteral("ip:")) + target},
        {QStringLiteral("host"), byId ? QString() : args.host},
        {QStringLiteral("port"), args.port},
        {QStringLiteral("password"), args.password},
        {QStringLiteral("relay"), args.relay},
        {QStringLiteral("relayKey"), args.relayKey},
        {QStringLiteral("accountTicketPath"), args.accountTicket},
        {QStringLiteral("remoteId"), args.id},
        {QStringLiteral("forceRelay"), args.forceRelay},
    });
    engine.loadFromModule("remoteflash", "SessionWindow");
    if (engine.rootObjects().isEmpty())
        return 1;

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    remoteflash::WindowTray tray(app, window, QStringLiteral("remoteflash - %1").arg(target));

    return app.exec();
}
