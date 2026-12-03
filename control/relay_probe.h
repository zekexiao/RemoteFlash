#pragma once

#include <QHostAddress>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>
#include <QtQml/qqmlregistration.h>

// Probes relay reachability from the client side, independent of whether the
// share backend is running: the relay serves both roles, so the sidebar status
// reflects this machine's own path to it. A lookup for a fixed id doubles as
// the probe — any well-formed reply, even NotFound, proves reachability, and
// this stays compatible with older relay builds that predate a dedicated ping.
class RelayProbe : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString server READ server WRITE setServer NOTIFY serverChanged)
    Q_PROPERTY(QString relayKey READ relayKey WRITE setRelayKey NOTIFY relayKeyChanged)
    Q_PROPERTY(int state READ state NOTIFY stateChanged)  // 0 unconfigured, 1 probing, 2 connected, 3 unreachable

public:
    explicit RelayProbe(QObject* parent = nullptr);

    QString server() const { return server_; }
    QString relayKey() const { return relayKey_; }

    void setRelayKey(const QString& key);
    void setServer(const QString& server);

    int state() const { return state_; }

signals:
    void serverChanged();
    void relayKeyChanged();
    void stateChanged();

private:
    void setState(int state);
    void tick();

    QString server_;
    QString relayKey_;
    QUdpSocket socket_;
    QTimer timer_;
    QHostAddress address_;
    quint16 port_ = 0;
    bool resolved_ = false;
    bool resolving_ = false;
    qint64 lastReplyMs_ = 0;
    int outstanding_ = 0;
    int state_ = 0;
};
