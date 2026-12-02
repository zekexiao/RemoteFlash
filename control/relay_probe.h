#pragma once

#include <QDateTime>
#include <QHostAddress>
#include <QHostInfo>
#include <QNetworkDatagram>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>
#include <QtQml/qqmlregistration.h>

#include "remoteflash/relay_protocol.h"
#include "remoteflash/relay_auth.h"

// Probes relay reachability from the client side, independent of whether the
// share backend is running: the relay serves both roles, so the sidebar status
// reflects this machines own path to it. A lookup for a fixed id doubles as
// the probe — any well-formed reply, even NotFound, proves reachability, and
// this stays compatible with older relay builds that predate a dedicated ping.
class RelayProbe : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString server READ server WRITE setServer NOTIFY serverChanged)
    Q_PROPERTY(QString relayKey READ relayKey WRITE setRelayKey NOTIFY relayKeyChanged)
    Q_PROPERTY(int state READ state NOTIFY stateChanged)  // 0 unconfigured, 1 probing, 2 connected, 3 unreachable

public:
    explicit RelayProbe(QObject* parent = nullptr) : QObject(parent) {
        connect(&socket_, &QUdpSocket::readyRead, this, [this] {
            while (socket_.hasPendingDatagrams()) {
                const QNetworkDatagram dg = socket_.receiveDatagram();
                const QByteArray data = dg.data();
                if (data.size() >= static_cast<int>(remoteflash::relay::kLookupReplySize) &&
                    remoteflash::relay::isControl(reinterpret_cast<const uint8_t*>(data.constData()),
                                                  static_cast<size_t>(data.size())) &&
                    static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::LookupReply) {
                    lastReplyMs_ = QDateTime::currentMSecsSinceEpoch();
                    setState(2);
                }
            }
        });
        connect(&timer_, &QTimer::timeout, this, [this] { tick(); });
        timer_.setInterval(2000);
    }

    QString server() const { return server_; }
    QString relayKey() const { return relayKey_; }

    void setRelayKey(const QString& key) {
        if (relayKey_ == key)
            return;
        relayKey_ = key;
        emit relayKeyChanged();
    }

    void setServer(const QString& server) {
        if (server_ == server)
            return;
        server_ = server;
        emit serverChanged();
        resolved_ = false;
        resolving_ = false;
        lastReplyMs_ = 0;
        outstanding_ = 0;
        if (server_.trimmed().isEmpty()) {
            timer_.stop();
            setState(0);
        } else {
            setState(1);
            tick();
            timer_.start();
        }
    }

    int state() const { return state_; }

signals:
    void serverChanged();
    void relayKeyChanged();
    void stateChanged();

private:
    void setState(int state) {
        if (state_ == state)
            return;
        state_ = state;
        emit stateChanged();
    }

    void tick() {
        QString host = server_.trimmed();
        quint16 port = remoteflash::relay::kDefaultPort;
        const auto colon = host.lastIndexOf(QLatin1Char(':'));
        if (colon >= 0) {
            port = static_cast<quint16>(host.mid(colon + 1).toUShort());
            host = host.left(colon);
        }
        if (host.isEmpty() || port == 0) {
            setState(0);
            return;
        }
        if (!resolved_ && !resolving_) {
            resolving_ = true;
            QHostInfo::lookupHost(host, this, [this, port](const QHostInfo& info) {
                resolving_ = false;
                if (!info.addresses().isEmpty()) {
                    for (const auto& a : info.addresses()) {
                        if (a.protocol() == QAbstractSocket::IPv4Protocol) {
                            address_ = a;
                            port_ = port;
                            resolved_ = true;
                            break;
                        }
                    }
                }
                if (!resolved_)
                    setState(3);
            });
            return;
        }
        if (!resolved_)
            return;

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        ++outstanding_;
        if (lastReplyMs_ == 0) {
            // Never heard anything: three unanswered probes means unreachable.
            setState(outstanding_ >= 3 ? 3 : 1);
        } else {
            const qint64 silence = now - lastReplyMs_;
            if (silence < 6000)
                setState(2);
            else if (silence < 11000)
                setState(1);  // was connected recently; degrade gracefully
            else
                setState(3);
        }

        uint8_t msg[96];
        size_t n = remoteflash::relay::writeLookupId(msg, "000000000");
        n = remoteflash::relay::appendAccessKeyAuth(msg, n, relayKey_.toStdString());
        socket_.writeDatagram(reinterpret_cast<const char*>(msg), static_cast<qint64>(n), address_, port_);
    }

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
