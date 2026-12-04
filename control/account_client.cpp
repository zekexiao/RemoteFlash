#include "account_client.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <algorithm>

#include "remoteflash/relay_protocol.h"
#include "secret_store.h"
#include "state_dir.h"

namespace {
QString normalizedServer(const QString& value) {
    QString server = value.trimmed();
    while (server.endsWith(QLatin1Char('/')))
        server.chop(1);
    return server;
}

QString errorText(const QJsonObject& json, int status) {
    const QString message = json.value(QStringLiteral("message")).toString();
    if (!message.isEmpty())
        return message;
    const QString error = json.value(QStringLiteral("error")).toString();
    if (!error.isEmpty())
        return error;
    return QStringLiteral("HTTP %1").arg(status);
}
}  // namespace

AccountClient::AccountClient(QObject* parent) : QObject(parent) {
    load();
}

void AccountClient::setServer(const QString& server) {
    const QString value = normalizedServer(server);
    if (server_ == value)
        return;
    server_ = value;
    emit serverChanged();
    persist();
}

void AccountClient::setEmail(const QString& email) {
    if (email_ == email)
        return;
    email_ = email.trimmed();
    emit emailChanged();
    persist();
}

void AccountClient::setEnabled(bool enabled) {
    if (enabled_ == enabled)
        return;
    enabled_ = enabled;
    if (!enabled) {
        // The feature switch is local intent, so disabling must not wait on a
        // network round trip. Dropping the token is enough: the server-side
        // token expires on its own.
        resetSession();
        setStatus(QStringLiteral("账号功能已关闭"));
    } else {
        setStatus(QStringLiteral("账号功能已启用"));
    }
    persist();
    emit enabledChanged();
}

void AccountClient::setStatus(const QString& text) {
    if (status_ == text)
        return;
    status_ = text;
    emit statusChanged();
}

void AccountClient::setSignedIn(bool value) {
    if (signedIn_ == value)
        return;
    signedIn_ = value;
    emit signedInChanged();
}

void AccountClient::resetSession() {
    token_.clear();
    setSignedIn(false);
    setPlan(QString());
    if (!devices_.isEmpty()) {
        devices_.clear();
        emit devicesChanged();
    }
}

void AccountClient::setPlan(const QString& plan) {
    if (plan_ == plan)
        return;
    plan_ = plan;
    emit planChanged();
}

void AccountClient::setAccountDeviceId(const QString& id) {
    if (accountDeviceId_ == id)
        return;
    accountDeviceId_ = id;
    emit accountDeviceIdChanged();
    persist();
}

void AccountClient::setCertPath(const QString& path) {
    const QString value = QFileInfo::exists(path) ? path : QString();
    if (certPath_ == value)
        return;
    certPath_ = value;
    emit certPathChanged();
}

QString AccountClient::hostStateFile(const char* name) const {
    return QString::fromStdString(remoteflash::state::file(name));
}

void AccountClient::persist() {
    QSettings settings;
    settings.setValue(QStringLiteral("remoteflash/accountEnabled"), enabled_);
    settings.setValue(QStringLiteral("remoteflash/accountServer"), server_);
    settings.setValue(QStringLiteral("remoteflash/accountEmail"), email_);
    settings.setValue(QStringLiteral("remoteflash/accountToken"), remoteflash::secret::protect(token_));
    settings.setValue(QStringLiteral("remoteflash/accountPlan"), plan_);
    settings.setValue(QStringLiteral("remoteflash/accountDeviceId"), accountDeviceId_);
}

void AccountClient::load() {
    QSettings settings;
    server_ = settings.value(QStringLiteral("remoteflash/accountServer")).toString();
    email_ = settings.value(QStringLiteral("remoteflash/accountEmail")).toString();
    token_ = remoteflash::secret::unprotect(settings.value(QStringLiteral("remoteflash/accountToken")).toString());
    plan_ = settings.value(QStringLiteral("remoteflash/accountPlan")).toString();
    accountDeviceId_ = settings.value(QStringLiteral("remoteflash/accountDeviceId")).toString();
    // Settings written before the switch existed have no enabled key. Keep a
    // configured or signed-in account visible instead of silently hiding it.
    const QString enabledKey = QStringLiteral("remoteflash/accountEnabled");
    enabled_ =
        settings.contains(enabledKey) ? settings.value(enabledKey).toBool() : !server_.isEmpty() || !token_.isEmpty();
    setCertPath(hostStateFile("account.cert"));
    signedIn_ = !token_.isEmpty();
}

AccountClient::Response AccountClient::request(const QByteArray& method, const QString& path, const QJsonObject& body,
                                               const QString& token) {
    Response out;
    if (server_.isEmpty()) {
        out.json = {{QStringLiteral("message"), QStringLiteral("请先填写账号服务器")}};
        return out;
    }
    const QUrl server(server_, QUrl::StrictMode);
    const QString host = server.host();
    const bool loopback = host == QStringLiteral("127.0.0.1") || host == QStringLiteral("::1");
    if (!server.isValid() || host.isEmpty() || server.authority().contains(QLatin1Char('@')) || server.hasQuery() ||
        server.hasFragment() ||
        (server.scheme() != QStringLiteral("https") && !(loopback && server.scheme() == QStringLiteral("http")))) {
        out.json = {{QStringLiteral("message"), QStringLiteral("账号服务器必须使用 HTTPS")}};
        return out;
    }
    QNetworkAccessManager manager;
    QNetworkRequest req(QUrl(server_ + path));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!token.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + token.toUtf8());

    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    QNetworkReply* reply = nullptr;
    if (method == "GET")
        reply = manager.get(req);
    else if (method == "POST")
        reply = manager.post(req, payload);
    else if (method == "DELETE")
        reply = manager.sendCustomRequest(req, "DELETE", payload);
    else
        return out;

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(12000);
    loop.exec();
    if (!reply->isFinished()) {
        reply->abort();
        out.json = {{QStringLiteral("message"), QStringLiteral("账号服务器超时")}};
        reply->deleteLater();
        return out;
    }
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid()) {
        out.json = {{QStringLiteral("message"), QStringLiteral("账号服务器返回了重定向")}};
        reply->deleteLater();
        return out;
    }
    const QByteArray data = reply->readAll();
    reply->deleteLater();
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error == QJsonParseError::NoError && doc.isObject())
        out.json = doc.object();
    else if (out.status == 0)
        out.json = {{QStringLiteral("message"), reply->errorString()}};
    return out;
}

void AccountClient::applyUser(const QJsonObject& user) {
    if (user.contains(QStringLiteral("email")))
        setEmail(user.value(QStringLiteral("email")).toString());
    setPlan(user.value(QStringLiteral("plan")).toString());
}

void AccountClient::login(const QString& server, const QString& email, const QString& password) {
    if (!enabled_) {
        setStatus(QStringLiteral("请先启用账号功能"));
        return;
    }
    setServer(server);
    setEmail(email);
    setStatus(QStringLiteral("正在登录..."));
    const Response r = request("POST", QStringLiteral("/v1/login"),
                               {{QStringLiteral("email"), email.trimmed()}, {QStringLiteral("password"), password}});
    if (r.status != 200 || !r.json.contains(QStringLiteral("token"))) {
        setStatus(errorText(r.json, r.status));
        setSignedIn(false);
        return;
    }
    token_ = r.json.value(QStringLiteral("token")).toString();
    applyUser(r.json.value(QStringLiteral("user")).toObject());
    setSignedIn(true);
    persist();
    setStatus(QStringLiteral("已登录"));
    refreshDevices();
    refreshHostCert();
}

void AccountClient::logout() {
    if (signedIn_)
        request("POST", QStringLiteral("/v1/logout"), {}, token_);
    resetSession();
    setStatus(QStringLiteral("未登录"));
    persist();
}

bool AccountClient::readHostIdentity(QString* hostKeyB64) {
    QFile file(hostStateFile("identity.key"));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = file.read(96);
    if (data.size() != 96)
        return false;
    *hostKeyB64 = QString::fromLatin1(data.left(32).toBase64());
    return true;
}

QString AccountClient::enrollHost(const QString& name) {
    if (!enabled_ || !signedIn_ || token_.isEmpty()) {
        setStatus(QStringLiteral("请先登录账号"));
        return {};
    }
    QString hostKey;
    if (!readHostIdentity(&hostKey)) {
        setStatus(QStringLiteral("请先启动一次共享主机，再注册设备"));
        return {};
    }
    const Response enrollment =
        request("POST", QStringLiteral("/v1/enrollments"),
                {{QStringLiteral("name"), name.trimmed().isEmpty() ? QStringLiteral("我的电脑") : name}}, token_);
    if (enrollment.status != 201 || !enrollment.json.contains(QStringLiteral("code"))) {
        setStatus(errorText(enrollment.json, enrollment.status));
        return {};
    }
    QString wanted;
    QFile idFile(hostStateFile("device.id"));
    if (idFile.open(QIODevice::ReadOnly)) {
        wanted = QString::fromLatin1(idFile.read(32)).trimmed();
        if (wanted.size() != static_cast<int>(remoteflash::relay::kIdSize))
            wanted.clear();
    }
    const Response claim = request("POST", QStringLiteral("/v1/claim"),
                                   {{QStringLiteral("code"), enrollment.json.value(QStringLiteral("code")).toString()},
                                    {QStringLiteral("host_key"), hostKey},
                                    {QStringLiteral("device_id"), wanted}},
                                   token_);
    if (claim.status != 201 || !claim.json.contains(QStringLiteral("cert"))) {
        setStatus(errorText(claim.json, claim.status));
        return {};
    }
    const QString deviceId = claim.json.value(QStringLiteral("device_id")).toString();
    const QByteArray cert = QByteArray::fromBase64(claim.json.value(QStringLiteral("cert")).toString().toLatin1());
    if (cert.size() != static_cast<int>(remoteflash::relay::kDeviceCertSize)) {
        setStatus(QStringLiteral("账号服务器返回的设备证书无效"));
        return {};
    }
    QFile certFile(hostStateFile("account.cert"));
    if (!certFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatus(QStringLiteral("无法写入设备证书"));
        return {};
    }
    certFile.write(cert);
    certFile.close();
    QFile idOut(hostStateFile("account.id"));
    if (idOut.open(QIODevice::WriteOnly | QIODevice::Truncate))
        idOut.write(deviceId.toLatin1());
    QFile refreshOut(hostStateFile("account.refresh"));
    if (refreshOut.open(QIODevice::WriteOnly | QIODevice::Truncate))
        refreshOut.write(
            remoteflash::secret::protect(claim.json.value(QStringLiteral("refresh_token")).toString()).toUtf8());
    setAccountDeviceId(deviceId);
    setCertPath(hostStateFile("account.cert"));
    setStatus(QStringLiteral("设备已注册，ID %1").arg(deviceId));
    refreshDevices();
    return deviceId;
}

void AccountClient::refreshHostCert() {
    if (!enabled_ || !signedIn_ || token_.isEmpty())
        return;
    QFile idFile(hostStateFile("account.id"));
    QFile refreshFile(hostStateFile("account.refresh"));
    if (!idFile.open(QIODevice::ReadOnly) || !refreshFile.open(QIODevice::ReadOnly))
        return;
    const QString deviceId = QString::fromLatin1(idFile.read(32)).trimmed();
    const QString refresh = remoteflash::secret::unprotect(QString::fromUtf8(refreshFile.readAll()).trimmed());
    QString hostKey;
    if (deviceId.isEmpty() || refresh.isEmpty() || !readHostIdentity(&hostKey))
        return;
    const Response r = request("POST", QStringLiteral("/v1/devices/refresh"),
                               {{QStringLiteral("device_id"), deviceId},
                                {QStringLiteral("refresh_token"), refresh},
                                {QStringLiteral("host_key"), hostKey}},
                               token_);
    if (r.status != 200 || !r.json.contains(QStringLiteral("cert"))) {
        setStatus(errorText(r.json, r.status));
        return;
    }
    const QByteArray cert = QByteArray::fromBase64(r.json.value(QStringLiteral("cert")).toString().toLatin1());
    QFile certFile(hostStateFile("account.cert"));
    if (certFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        certFile.write(cert);
        setCertPath(hostStateFile("account.cert"));
        setStatus(QStringLiteral("设备证书已刷新"));
    }
}

bool AccountClient::hasDevice(const QString& deviceId) const {
    for (const QVariant& value : devices_) {
        if (value.toMap().value(QStringLiteral("deviceId")).toString() == deviceId)
            return true;
    }
    return false;
}

QString AccountClient::ticketFor(const QString& deviceId) {
    if (!enabled_ || !signedIn_ || token_.isEmpty() ||
        deviceId.size() != static_cast<int>(remoteflash::relay::kIdSize)) {
        // Signing out must end sessions that depend on this credential, not
        // look like a transient network error.
        ticketFailureStatus_ = 401;
        return {};
    }
    const Response r = request("POST", QStringLiteral("/v1/devices/%1/ticket").arg(deviceId), {}, token_);
    if (r.status != 200 || !r.json.contains(QStringLiteral("ticket"))) {
        ticketFailureStatus_ = r.status;
        setStatus(errorText(r.json, r.status));
        if (r.status == 401) {
            token_.clear();
            setSignedIn(false);
            persist();
        }
        return {};
    }
    ticketFailureStatus_ = 0;
    const QByteArray ticket = QByteArray::fromBase64(r.json.value(QStringLiteral("ticket")).toString().toLatin1());
    if (ticket.size() != static_cast<int>(remoteflash::relay::kSessionTicketSize)) {
        setStatus(QStringLiteral("账号服务器返回的会话票据无效"));
        ticketFailureStatus_ = 500;  // treat a malformed reply as transient
        return {};
    }
    // expires_at drives how often the session launcher refreshes the file.
    int ttl = ticketTtlSecs_ > 0 ? ticketTtlSecs_ : 3600;
    if (r.json.contains(QStringLiteral("expires_at"))) {
        const qint64 expiresAt = static_cast<qint64>(r.json.value(QStringLiteral("expires_at")).toDouble());
        const qint64 remaining = expiresAt - QDateTime::currentSecsSinceEpoch();
        if (remaining > 0)
            ttl = static_cast<int>(std::clamp<qint64>(remaining, 60, 7 * 24 * 3600));
    }
    if (ttl != ticketTtlSecs_) {
        ticketTtlSecs_ = ttl;
        emit ticketTtlSecsChanged();
    }
    const QString path = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                             .filePath(QStringLiteral("remoteflash-ticket-%1.bin").arg(deviceId));
    // Write in place rather than replacing the file: the session process polls
    // it, and a rename can fail while that reader holds the file open on
    // Windows. The session rejects any read that is not exactly one ticket, so
    // a torn write is ignored instead of used.
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(ticket) != ticket.size()) {
        setStatus(QStringLiteral("无法写入会话票据"));
        return {};
    }
    out.close();
    return path;
}

void AccountClient::refreshDevices() {
    if (!enabled_ || !signedIn_ || token_.isEmpty())
        return;
    const Response r = request("GET", QStringLiteral("/v1/devices"), {}, token_);
    if (r.status != 200 || !r.json.contains(QStringLiteral("devices"))) {
        setStatus(errorText(r.json, r.status));
        return;
    }
    devices_.clear();
    for (const auto& value : r.json.value(QStringLiteral("devices")).toArray()) {
        const QJsonObject device = value.toObject();
        QVariantMap row;
        row.insert(QStringLiteral("deviceId"), device.value(QStringLiteral("device_id")).toString());
        row.insert(QStringLiteral("name"), device.value(QStringLiteral("name")).toString());
        row.insert(QStringLiteral("owner"), device.value(QStringLiteral("owner")).toBool());
        row.insert(QStringLiteral("permission"), device.value(QStringLiteral("permission")).toString());
        devices_.append(row);
    }
    emit devicesChanged();
    setStatus(QStringLiteral("设备列表已更新"));
}
