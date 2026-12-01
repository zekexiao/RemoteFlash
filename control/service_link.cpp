#include "service_link.h"

#include <QStringList>

#include "service_protocol.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

ServiceLink::ServiceLink(QObject* parent) : QObject(parent) {
    connect(&socket_, &QLocalSocket::readyRead, this, &ServiceLink::onReadyRead);
    connect(&socket_, &QLocalSocket::disconnected, this, [this] {
        pending_.clear();
        emit disconnected();
    });
}

bool ServiceLink::present() {
#ifdef Q_OS_WIN
    // Zero-timeout probe: nonzero means an instance is available, and
    // ERROR_PIPE_BUSY means instances exist but are all connected.
    if (WaitNamedPipeW(remoteflash::service::kPipePath, 0))
        return true;
    return GetLastError() == ERROR_PIPE_BUSY;
#else
    return false;
#endif
}

bool ServiceLink::connectToService(int timeoutMs) {
#ifdef Q_OS_WIN
    if (socket_.state() == QLocalSocket::ConnectedState)
        return true;
    socket_.abort();
    socket_.connectToServer(QString::fromLatin1(remoteflash::service::kPipeName));
    if (!socket_.waitForConnected(timeoutMs)) {
        socket_.abort();
        return false;
    }
    // The service sends a snapshot immediately. A client it rejects (another
    // session than the active console) is disconnected without sending a byte,
    // so waiting for the first line makes that rejection visible instead of
    // writing commands into a dead pipe.
    if (!socket_.waitForReadyRead(1000)) {
        socket_.abort();
        return false;
    }
    onReadyRead();
    return true;
#else
    (void)timeoutMs;
    return false;
#endif
}

bool ServiceLink::connected() const {
    return socket_.state() == QLocalSocket::ConnectedState;
}

void ServiceLink::send(const QString& line) {
    if (!connected())
        return;
    socket_.write(line.toUtf8() + '\n');
    socket_.flush();
}

void ServiceLink::disconnectFromService() {
    if (socket_.state() == QLocalSocket::UnconnectedState)
        return;
    socket_.disconnectFromServer();
    socket_.abort();
    pending_.clear();
}

void ServiceLink::onReadyRead() {
    pending_.append(socket_.readAll());
    for (;;) {
        const int end = pending_.indexOf('\n');
        if (end < 0)
            break;
        QByteArray line = pending_.left(end);
        pending_.remove(0, end + 1);
        if (line.endsWith('\r'))
            line.chop(1);
        if (!line.isEmpty())
            emit lineReceived(QString::fromUtf8(line));
    }
}
