#include "elevated_start.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QLocalSocket>
#include <QSettings>
#include <QVariant>

#include "remoteflash/log.h"
#include "secret_store.h"
#include "service_protocol.h"

namespace {

// The QML Settings type stores properties under its category ("remoteflash")
// with the application's organization/name ("remoteflash"/"remoteflash"). The
// fallbacks mirror the QML property defaults so a fresh profile (where a key
// was never written) still produces a valid configuration.
QVariant setting(const char* key, const QVariant& fallback) {
    QSettings settings;
    return settings.value(QStringLiteral("remoteflash/") + QLatin1String(key), fallback);
}

}  // namespace

int runElevatedStart() {
    remoteflash::service::HostConfig config;
    config.wanted = true;
    config.port = setting("savedHostPort", 47800).toInt();
    config.fps = setting("savedFps", 144).toInt();
    config.bitrateMbps = setting("savedBitrate", 30).toInt();
    config.codec = setting("savedCodecIndex", 0).toInt() == 0 ? "hevc" : "h264";
    const int chromaIndex = setting("savedChromaIndex", 0).toInt();
    config.chroma = chromaIndex == 1 ? "444" : (chromaIndex == 2 ? "gray" : "420");
    config.monitor = setting("savedMonitor", 0).toInt();
    config.adaptive = setting("savedAdaptive", true).toBool();
    config.relay = setting("savedRelay", QString()).toString().toStdString();
    config.relayKey = remoteflash::secret::unprotect(setting("savedRelayKey", QString()).toString()).toStdString();
    config.forceRelay = setting("savedForceRelay", false).toBool();
    config.tempPasswordMode = setting("savedTempPasswordMode", 0).toInt();
    if (!remoteflash::service::validHostConfig(config)) {
        remoteflash::log::error("elevated start: persisted host configuration is invalid\n");
        return 2;
    }
    const QString permanent = remoteflash::secret::unprotect(setting("savedPermanentPassword", QString()).toString());

    QLocalSocket socket;
    socket.connectToServer(QString::fromLatin1(remoteflash::service::kPipeName));
    if (!socket.waitForConnected(3000)) {
        remoteflash::log::error("elevated start: cannot connect to the service pipe\n");
        return 1;
    }
    socket.write(QString::fromStdString(remoteflash::service::serializeStart(config)).toUtf8() + '\n');
    if (!permanent.isEmpty())
        socket.write(QStringLiteral("permanent ").toUtf8() + permanent.toUtf8() + '\n');
    socket.flush();

    // Read until the service reports an outcome, so a rejected or failed start
    // is visible in the exit code and in the control log.
    QByteArray pending;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 4000) {
        if (!socket.waitForReadyRead(400))
            continue;
        pending += socket.readAll();
        for (;;) {
            const int end = pending.indexOf('\n');
            if (end < 0)
                break;
            const QByteArray line = pending.left(end);
            pending.remove(0, end + 1);
            if (line.startsWith("@event service running"))
                return 0;
            if (line.startsWith("@event service failed")) {
                remoteflash::log::error("elevated start: %s\n", line.constData());
                return 3;
            }
            if (line.startsWith("@event service error")) {
                remoteflash::log::error("elevated start: %s\n", line.constData());
                return 3;
            }
        }
    }
    // The service accepted the command; the host may still be starting.
    return 0;
}
