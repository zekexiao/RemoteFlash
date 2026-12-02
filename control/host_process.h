#pragma once

#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

class ServiceLink;

class HostProcess : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(bool serviceMode READ serviceMode NOTIFY serviceModeChanged)
    Q_PROPERTY(bool available READ available NOTIFY executablePathChanged)
    Q_PROPERTY(QString executablePath READ executablePath WRITE setExecutablePath NOTIFY executablePathChanged)
    Q_PROPERTY(QString resolvedExecutablePath READ resolvedExecutablePath NOTIFY executablePathChanged)
    Q_PROPERTY(QString password READ password NOTIFY passwordChanged)
    Q_PROPERTY(QString deviceId READ deviceId NOTIFY deviceIdChanged)
    Q_PROPERTY(int relayState READ relayState NOTIFY relayStateChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
    Q_PROPERTY(QString logText READ logText NOTIFY logTextChanged)
    Q_PROPERTY(QString localAddresses READ localAddresses CONSTANT)

public:
    explicit HostProcess(QObject* parent = nullptr);
    ~HostProcess() override;

    bool running() const { return running_; }
    bool available() const;
    // True when the host is owned by remoteflash_service.exe rather than a
    // QProcess child; the lifetime still follows this control center (the
    // service stops the host when the last control center disconnects).
    bool serviceMode() const { return serviceMode_; }
    QString executablePath() const { return executableOverride_; }
    void setExecutablePath(const QString& path);
    QString resolvedExecutablePath() const { return resolveExecutable(); }
    QString password() const { return password_; }
    QString deviceId() const { return deviceId_; }
    int relayState() const { return relayState_; }
    QString statusText() const { return statusText_; }
    QString logText() const { return logText_; }
    QString localAddresses() const { return localAddresses_; }

    Q_INVOKABLE bool start(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma, int monitor,
                           bool adaptive, const QString& permanentPassword, const QString& relay,
                           const QString& relayKey, bool forceRelay = false, int tempPasswordMode = 0);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void applyConfig(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma,
                                 int monitor, bool adaptive, const QString& permanentPassword, const QString& relay,
                                 const QString& relayKey, bool forceRelay = false, int tempPasswordMode = 0);
    Q_INVOKABLE void clearLog();
    // Host command channel: the host's stdin in portable mode, the service
    // pipe in service mode. rotate hands out a fresh temporary password
    // immediately; setPermanentPasswordLive updates the permanent password live
    // (empty clears it); setTempPasswordModeLive switches expiration policy
    // (0 after-use, 1 daily). All are no-ops when the host is not running; the
    // launch-time values come from the start() arguments either way.
    Q_INVOKABLE void rotatePassword();
    Q_INVOKABLE void setPermanentPasswordLive(const QString& password);
    Q_INVOKABLE void setTempPasswordModeLive(int mode);

signals:
    void runningChanged();
    void serviceModeChanged();
    void executablePathChanged();
    void relayStateChanged();
    void deviceIdChanged();
    void passwordChanged();
    void statusTextChanged();
    void logTextChanged();

private:
    struct Config {
        int port = 0;
        int fps = 0;
        int bitrateMbps = 0;
        QString codec;
        QString chroma;
        int monitor = 0;
        bool adaptive = true;
        QString permanentPassword;
        QString relay;
        QString relayKey;
        bool forceRelay = false;
        int tempPasswordMode = 0;

        bool sameIgnoringPermanent(const Config& o) const {
            return port == o.port && fps == o.fps && bitrateMbps == o.bitrateMbps && codec == o.codec &&
                   chroma == o.chroma && monitor == o.monitor && adaptive == o.adaptive && relay == o.relay &&
                   relayKey == o.relayKey && forceRelay == o.forceRelay && tempPasswordMode == o.tempPasswordMode;
        }
    };

    Config makeConfig(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma, int monitor,
                      bool adaptive, const QString& permanentPassword, const QString& relay, const QString& relayKey,
                      bool forceRelay, int tempPasswordMode) const;
    bool launch(const Config& config);
    // Service mode: the host belongs to remoteflash-service.exe, which owns the
    // process and the lifetime. These send the same commands the stdin channel
    // used to carry and consume the same output lines through the pipe.
    bool startServiceMode(const Config& config);
    // The service refused to launch the SYSTEM host without consent: ask for
    // UAC and let the one-shot elevated helper re-send the command.
    void requestHostElevation();
    void sendServiceCommand(const QString& line);
    void handleServiceLine(const QString& line);
    void handleServiceEvent(const QString& value);
    void attachService();
    void gracefulStop();
    QString resolveExecutable() const;
    void appendLog(const QString& line);
    void handleOutputLine(const QString& line);
    void readProcessOutput();
    void setRunning(bool running);
    void setPassword(const QString& password);
    void setDeviceId(const QString& id);
    void setRelayState(int state);
    void setStatusText(const QString& status);

    QProcess process_;
    QTimer restartTimer_;
    QTimer killTimer_;
    QTimer stableTimer_;
    QTimer serviceWatchTimer_;
    ServiceLink* service_ = nullptr;
    bool serviceMode_ = false;
    QString executableOverride_;
    QString password_;
    QString deviceId_;
    int relayState_ = 0;  // 0 none, 1 registering, 2 registered
    QString statusText_;
    QString logText_;
    QString localAddresses_;
    QStringList logLines_;
    bool running_ = false;
    bool expectStop_ = false;
    bool wanted_ = false;
    bool restartingForConfig_ = false;
    int backoffIndex_ = 0;
    QString permanentPassword_;
    Config config_;
    Config pendingConfig_;
};
