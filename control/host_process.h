#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

class HostBroker;
class LocalHostBroker;
class ServiceHostBroker;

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
    // The host's ed25519 identity fingerprint (64 lowercase hex chars), shown
    // so a direct-mode client can compare the key it is about to pin.
    Q_PROPERTY(QString hostFingerprint READ hostFingerprint NOTIFY hostFingerprintChanged)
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
    QString hostFingerprint() const { return hostFingerprint_; }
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
    // Host command channel. Both modes speak the same service line protocol;
    // the broker decides whether it reaches remoteflash_service.exe or the
    // portable child process. rotate hands out a fresh temporary password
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
    void hostFingerprintChanged();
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
    bool startOnBroker();
    // The service refused to launch the SYSTEM host without consent: ask for
    // UAC and let the one-shot elevated helper re-send the command.
    void requestHostElevation();
    void handleBrokerLine(const QString& line);
    void handleServiceEvent(const QString& value);
    void attachService();
    QString resolveExecutable() const;
    void appendLog(const QString& line);
    void handleOutputLine(const QString& line);
    void setRunning(bool running);
    void setPassword(const QString& password);
    void setDeviceId(const QString& id);
    void setHostFingerprint(const QString& fingerprint);
    void setRelayState(int state);
    void setStatusText(const QString& status);

    LocalHostBroker* local_ = nullptr;
    ServiceHostBroker* serviceBroker_ = nullptr;
    HostBroker* broker_ = nullptr;
    bool serviceMode_ = false;
    QString executableOverride_;
    QString password_;
    QString deviceId_;
    QString hostFingerprint_;
    int relayState_ = 0;  // 0 none, 1 registering, 2 registered
    QString statusText_;
    QString logText_;
    QString localAddresses_;
    QStringList logLines_;
    bool running_ = false;
    bool wanted_ = false;
    Config config_;
};
