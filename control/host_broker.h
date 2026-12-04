#pragma once

#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

#include "service_protocol.h"

class ServiceLink;

// One line-oriented channel to whoever owns the host process. The control
// center only ever speaks the service protocol (start/stop/rotate/permanent/
// tempmode down, log and @event lines up); the broker hides whether the host
// is run by remoteflash_service.exe or by this process.
class HostBroker : public QObject {
    Q_OBJECT

public:
    explicit HostBroker(QObject* parent = nullptr) : QObject(parent) {}
    ~HostBroker() override = default;

    virtual bool available() const = 0;
    virtual bool connected() const = 0;
    // Attaches to the owner without starting the host. Idempotent.
    virtual bool open() = 0;
    virtual void send(const QString& line) = 0;

signals:
    void lineReceived(const QString& line);
    void disconnected();
    void reconnected();
};

// Portable mode: implements the same command protocol in-process and owns a
// QProcess child. It reports the same @event service ... lines as the real
// service, so HostProcess has a single state machine.
class LocalHostBroker : public HostBroker {
    Q_OBJECT

public:
    explicit LocalHostBroker(QObject* parent = nullptr);
    ~LocalHostBroker() override;

    void setExecutablePath(const QString& path);
    QString executablePath() const { return executableOverride_; }
    QString resolvedExecutable() const;

    bool available() const override;
    bool connected() const override { return available(); }
    bool open() override { return available(); }
    void send(const QString& line) override;

private:
    void launch(const remoteflash::service::HostConfig& config);
    void stopHost(bool graceful);
    void writeHost(const QString& line);
    void handleExit(int code, QProcess::ExitStatus status);
    void report(const QString& line);
    void reportEvent(const QString& value);
    QString resolveExecutable() const;

    QProcess process_;
    QTimer restartTimer_;
    QTimer killTimer_;
    QTimer stableTimer_;
    QString executableOverride_;
    remoteflash::service::HostConfig config_;
    QString permanent_;
    bool wanted_ = false;
    bool expectStop_ = false;
    bool restartingForConfig_ = false;
    int backoffIndex_ = 0;
};

// Service mode: wraps the named-pipe link and reconnects when the service, the
// control center's pipe or the console session is briefly unavailable.
class ServiceHostBroker : public HostBroker {
    Q_OBJECT

public:
    explicit ServiceHostBroker(QObject* parent = nullptr);

    bool available() const override;
    bool connected() const override;
    bool open() override;
    void send(const QString& line) override;

private:
    ServiceLink* link_ = nullptr;
    QTimer watch_;
    bool attached_ = false;
};
