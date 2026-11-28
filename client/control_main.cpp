#include <QCommandLineParser>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>

#include "connect_args.h"

// mslink is the control center: a small management window with the sidebar
// (home/history/settings, session list, relay status). It contains no video
// pipeline at all; connections are separate mslink_client processes.
int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("mslink"));
    QCoreApplication::setOrganizationName(QStringLiteral("mslink"));
    QQuickStyle::setStyle(QStringLiteral("Material"));

    QCommandLineParser parser;
    parser.addHelpOption();
    mslinkcli::addConnectOptions(parser);
    parser.process(app);
    const mslinkcli::ConnectArgs args = mslinkcli::connectArgsFrom(parser);
    if (args.pinProvided && args.pin.size() != 6)
        parser.showHelp(2);
    const QString initialHost = (args.pinProvided || args.hostProvided) ? args.host : QString();

    QQmlApplicationEngine engine;
    engine.addImportPath(QLibraryInfo::path(QLibraryInfo::QmlImportsPath));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.setInitialProperties({
        {QStringLiteral("initialHost"), initialHost},
        {QStringLiteral("initialPort"), args.port},
        {QStringLiteral("initialPin"), args.pin},
        {QStringLiteral("initialRelay"), args.relay},
        {QStringLiteral("initialId"), args.id},
        {QStringLiteral("initialForceRelay"), args.forceRelay},
        {QStringLiteral("autoConnect"), args.pinProvided},
    });
    engine.loadFromModule("mslinkmain", "Main");
    return app.exec();
}
