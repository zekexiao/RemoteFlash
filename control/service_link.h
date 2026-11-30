#pragma once

#include <QByteArray>
#include <QObject>
#include <QLocalSocket>
#include <QString>

// Control-center side of remoteflash_service.exe. When the service is
// installed the host process belongs to it, so the control center connects to
// the service pipe instead of spawning a child: the same line protocol
// (commands down, @event/log lines up) travels over the pipe.
class ServiceLink : public QObject {
    Q_OBJECT

public:
    explicit ServiceLink(QObject* parent = nullptr);

    // Cheap presence probe that does not block. False on non-Windows builds and
    // when the service is not installed or not running.
    static bool present();

    bool connectToService(int timeoutMs = 300);
    bool connected() const;
    void send(const QString& line);
    void disconnectFromService();

signals:
    void lineReceived(const QString& line);
    void disconnected();

private:
    void onReadyRead();

    QLocalSocket socket_;
    QByteArray pending_;
};
