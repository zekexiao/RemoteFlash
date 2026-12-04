#pragma once

#include <QJsonObject>
#include <QObject>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

// Small synchronous client for the account control plane. Requests are short
// (login, enroll, ticket) and run on the GUI thread with a timeout; the relay
// data plane never depends on this object.
class AccountClient : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString server READ server WRITE setServer NOTIFY serverChanged)
    Q_PROPERTY(QString email READ email WRITE setEmail NOTIFY emailChanged)
    // Master switch for the optional account feature. Turning it off clears
    // the local session and stops ticket requests; the host's device
    // registration (account.cert/account.id) is kept so re-enabling does not
    // require enrolling the machine again.
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY signedInChanged)
    Q_PROPERTY(QString plan READ plan NOTIFY planChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)
    Q_PROPERTY(QString accountDeviceId READ accountDeviceId NOTIFY accountDeviceIdChanged)
    Q_PROPERTY(QString certPath READ certPath NOTIFY certPathChanged)
    // Lifetime of the last issued ticket, from the server's expires_at. The
    // session launcher uses it to refresh before the credential expires.
    Q_PROPERTY(int ticketTtlSecs READ ticketTtlSecs NOTIFY ticketTtlSecsChanged)

public:
    explicit AccountClient(QObject* parent = nullptr);

    QString server() const { return server_; }
    void setServer(const QString& server);
    QString email() const { return email_; }
    void setEmail(const QString& email);
    bool enabled() const { return enabled_; }
    void setEnabled(bool enabled);
    bool signedIn() const { return signedIn_; }
    QString plan() const { return plan_; }
    QString status() const { return status_; }
    QVariantList devices() const { return devices_; }
    QString accountDeviceId() const { return accountDeviceId_; }
    QString certPath() const { return certPath_; }
    int ticketTtlSecs() const { return ticketTtlSecs_; }
    // HTTP status of the last ticketFor failure (0 = transport error). The
    // session launcher keeps a live session on a network blip but closes it on
    // 401/403/404, which mean the credential is definitively refused.
    int ticketFailureStatus() const { return ticketFailureStatus_; }

    Q_INVOKABLE void login(const QString& server, const QString& email, const QString& password);
    Q_INVOKABLE void logout();
    // Enrolls the local host identity and writes account.cert/account.id into
    // the host state directory. Returns the assigned device id, or empty.
    Q_INVOKABLE QString enrollHost(const QString& name);
    // Returns a path to a short-lived ticket file, or empty on failure.
    Q_INVOKABLE QString ticketFor(const QString& deviceId);
    Q_INVOKABLE bool hasDevice(const QString& deviceId) const;
    Q_INVOKABLE void refreshDevices();
    Q_INVOKABLE void refreshHostCert();

signals:
    void serverChanged();
    void emailChanged();
    void enabledChanged();
    void signedInChanged();
    void planChanged();
    void statusChanged();
    void devicesChanged();
    void accountDeviceIdChanged();
    void certPathChanged();
    void ticketTtlSecsChanged();

private:
    struct Response {
        int status = 0;
        QJsonObject json;
    };

    Response request(const QByteArray& method, const QString& path, const QJsonObject& body = {},
                     const QString& token = {});
    void applyUser(const QJsonObject& user);
    void resetSession();
    void setStatus(const QString& text);
    void setSignedIn(bool value);
    void setPlan(const QString& plan);
    void setAccountDeviceId(const QString& id);
    void setCertPath(const QString& path);
    void persist();
    void load();
    bool readHostIdentity(QString* hostKeyB64);
    QString hostStateFile(const char* name) const;

    QString server_;
    QString email_;
    QString token_;
    bool enabled_ = false;
    bool signedIn_ = false;
    QString plan_;
    QString status_;
    QVariantList devices_;
    QString accountDeviceId_;
    QString certPath_;
    int ticketTtlSecs_ = 0;
    int ticketFailureStatus_ = 0;
};
