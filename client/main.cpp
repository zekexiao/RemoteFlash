#include <QCommandLineParser>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>

#include "tf/protocol.h"

// tf_client is a pure session process: one process per remote connection,
// spawned by the tf_main control center (or by hand for scripting). The
// window closing ends the process. Isolating sessions this way means a
// decoder or driver crash only takes down its own window.
int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("TypeFast"));
    QCoreApplication::setOrganizationName(QStringLiteral("TypeFast"));
    QQuickStyle::setStyle(QStringLiteral("Material"));

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption hostOpt(QStringLiteral("host"), QStringLiteral("Host to connect to."),
                                     QStringLiteral("address"), QStringLiteral("127.0.0.1"));
    const QCommandLineOption portOpt(QStringLiteral("port"), QStringLiteral("Host UDP port."), QStringLiteral("port"),
                                     QString::number(tf::kDefaultPort));
    const QCommandLineOption pinOpt(QStringLiteral("pin"), QStringLiteral("6-digit pairing PIN printed by the host."),
                                    QStringLiteral("pin"));
    const QCommandLineOption relayOpt(QStringLiteral("relay"),
                                      QStringLiteral("Relay rendezvous server, host[:port]; direct connections fall back to it."),
                                      QStringLiteral("relay"));
    const QCommandLineOption idOpt(QStringLiteral("id"), QStringLiteral("9-digit device id registered at the relay."),
                                   QStringLiteral("id"));
    const QCommandLineOption forceRelayOpt(QStringLiteral("force-relay"),
                                           QStringLiteral("Never use the direct path; all traffic goes through the relay."));
    parser.addOptions({hostOpt, portOpt, pinOpt, relayOpt, idOpt, forceRelayOpt});
    parser.process(app);
    if (!parser.isSet(pinOpt) || parser.value(pinOpt).size() != 6)
        parser.showHelp(2);

#ifdef Q_OS_WIN
    // The decoder shares the scene graph's D3D11 device for zero-copy rendering.
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
#endif

    const QString id = parser.value(idOpt);
    const QString target = !id.isEmpty() ? id : parser.value(hostOpt);

    QQmlApplicationEngine engine;
    engine.addImportPath(QLibraryInfo::path(QLibraryInfo::QmlImportsPath));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.setInitialProperties({
        {QStringLiteral("target"), target},
        {QStringLiteral("skey"), (!id.isEmpty() ? QStringLiteral("id:") : QStringLiteral("ip:")) + target},
        {QStringLiteral("host"), id.isEmpty() ? parser.value(hostOpt) : QString()},
        {QStringLiteral("port"), parser.value(portOpt).toInt()},
        {QStringLiteral("pin"), parser.value(pinOpt)},
        {QStringLiteral("relay"), parser.value(relayOpt)},
        {QStringLiteral("remoteId"), id},
        {QStringLiteral("forceRelay"), parser.isSet(forceRelayOpt)},
    });
    engine.loadFromModule("TypeFast", "SessionWindow");
    return app.exec();
}
