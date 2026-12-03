#include "single_instance.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QThread>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "connect_args.h"

namespace remoteflash::control {
namespace {

QString instanceDataPath() {
    // The lock is machine/session state, not user data that should roam.
    QString path = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (path.isEmpty()) {
        const QByteArray userKey =
            QCryptographicHash::hash(QDir::homePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
        path = QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("remoteflash-") + QString::fromLatin1(userKey));
    }
    QDir().mkpath(path);
    return path;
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

}  // namespace

QString instanceLockPath() {
    return QDir(instanceDataPath()).absoluteFilePath(QStringLiteral("control-center.lock"));
}

QString instanceServerName(const QString& lockPath) {
    const QByteArray digest = QCryptographicHash::hash(lockPath.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QStringLiteral("remoteflash-control-") + QString::fromLatin1(digest);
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

    QMetaObject::invokeMethod(window, "connectFromCli", Qt::QueuedConnection, Q_ARG(QVariant, args.host),
                              Q_ARG(QVariant, args.port), Q_ARG(QVariant, args.password), Q_ARG(QVariant, args.relay),
                              Q_ARG(QVariant, args.relayKey), Q_ARG(QVariant, args.accountTicket),
                              Q_ARG(QVariant, args.id), Q_ARG(QVariant, args.forceRelay));
}

}  // namespace remoteflash::control
