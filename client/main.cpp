#include <QCommandLineParser>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>

#include "tf/protocol.h"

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
    const bool pinProvided = parser.isSet(pinOpt);
    if (pinProvided && parser.value(pinOpt).size() != 6) {
        parser.showHelp(2);
    }
    const QString initialHost =
        (pinProvided || parser.isSet(hostOpt)) ? parser.value(hostOpt) : QString();

#ifdef Q_OS_WIN
    // The decoder shares the scene graph's D3D11 device for zero-copy rendering.
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
#endif

    QQmlApplicationEngine engine;
    engine.addImportPath(QLibraryInfo::path(QLibraryInfo::QmlImportsPath));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.setInitialProperties({
        {QStringLiteral("initialHost"), initialHost},
        {QStringLiteral("initialPort"), parser.value(portOpt).toInt()},
        {QStringLiteral("initialPin"), parser.value(pinOpt)},
        {QStringLiteral("initialRelay"), parser.value(relayOpt)},
        {QStringLiteral("initialId"), parser.value(idOpt)},
        {QStringLiteral("initialForceRelay"), parser.isSet(forceRelayOpt)},
        {QStringLiteral("autoConnect"), pinProvided},
    });
    engine.loadFromModule("TypeFast", "Main");
    return app.exec();
}
