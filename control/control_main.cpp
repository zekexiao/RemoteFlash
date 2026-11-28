#include <QCommandLineParser>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QQmlApplicationEngine>
#include <QQuickStyle>

#include "connect_args.h"

// remoteflash is the control center: a small management window with the sidebar
// (home/history/settings, session list, relay status). It contains no video
// pipeline at all; connections are separate remoteflash_client processes.
int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("remoteflash"));
    QCoreApplication::setOrganizationName(QStringLiteral("remoteflash"));
    QQuickStyle::setStyle(QStringLiteral("Material"));

    QCommandLineParser parser;
    parser.addHelpOption();
    remoteflashcli::addConnectOptions(parser);
    parser.process(app);
    const remoteflashcli::ConnectArgs args = remoteflashcli::connectArgsFrom(parser);
    if (args.passwordProvided && (args.password.size() < 4 || args.password.size() > 32))
        parser.showHelp(2);
    const QString initialHost = (args.passwordProvided || args.hostProvided) ? args.host : QString();

    QQmlApplicationEngine engine;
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
    return app.exec();
}
