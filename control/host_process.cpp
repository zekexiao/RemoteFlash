#include "host_process.h"

#include <QHostAddress>
#include <QNetworkInterface>
#include <QTimer>

#include <algorithm>
#include <iterator>

#include "elevation.h"
#include "host_broker.h"
#include "remoteflash/log.h"
#include "service_link.h"
#include "service_protocol.h"

namespace {

int addressRank(const QString& address) {
    if (address.startsWith(QStringLiteral("100.")))
        return 0;
    if (address.startsWith(QStringLiteral("10.")) || address.startsWith(QStringLiteral("192.168.")))
        return 1;
    return 2;
}

}  // namespace

HostProcess::HostProcess(QObject* parent) : QObject(parent) {
    QStringList addresses;
    const auto allAddresses = QNetworkInterface::allAddresses();
    for (const QHostAddress& address : allAddresses) {
        if (address.protocol() != QAbstractSocket::IPv4Protocol || address.isLoopback() || address.isLinkLocal())
            continue;
        const QString text = address.toString();
        if (!addresses.contains(text))
            addresses.append(text);
    }
    std::sort(addresses.begin(), addresses.end(), [](const QString& a, const QString& b) {
        const int ra = addressRank(a), rb = addressRank(b);
        return ra == rb ? a < b : ra < rb;
    });
    localAddresses_ = addresses.join(QStringLiteral("  "));

    local_ = new LocalHostBroker(this);
    serviceBroker_ = new ServiceHostBroker(this);
    statusText_ = available() ? QStringLiteral("后台未运行") : QStringLiteral("未找到 remoteflash_host.exe");
    for (HostBroker* broker : {static_cast<HostBroker*>(local_), static_cast<HostBroker*>(serviceBroker_)}) {
        connect(broker, &HostBroker::lineReceived, this, &HostProcess::handleBrokerLine);
        connect(broker, &HostBroker::disconnected, this, [this] {
            if (serviceMode_)
                appendLog(QStringLiteral("[界面] 后台服务连接已断开，正在重连"));
        });
    }
    connect(serviceBroker_, &HostBroker::reconnected, this, [this] {
        appendLog(QStringLiteral("[界面] 已重新连接到后台服务"));
        // The service stops the host when the last control center disconnects,
        // so a reattached control center re-asserts the configuration.
        if (wanted_)
            startOnBroker();
    });
    QTimer::singleShot(0, this, &HostProcess::attachService);
}

HostProcess::~HostProcess() = default;

bool HostProcess::available() const {
    if (ServiceLink::present())
        return true;
    return local_->available();
}

void HostProcess::attachService() {
    if (!ServiceLink::present())
        return;
    if (serviceMode_) {
        // Reconnection is normally driven by ServiceHostBroker's watch timer;
        // this covers a start() that arrives while the pipe is still down.
        if (!serviceBroker_->connected())
            serviceBroker_->open();
        return;
    }
    if (!serviceBroker_->open())
        return;
    serviceMode_ = true;
    broker_ = serviceBroker_;
    appendLog(QStringLiteral("[界面] 已连接到后台服务（服务模式）"));
    remoteflash::log::info("control: attached to remoteflash service");
    emit serviceModeChanged();
    emit executablePathChanged();
}

void HostProcess::setExecutablePath(const QString& path) {
    if (executableOverride_ == path)
        return;
    executableOverride_ = path;
    local_->setExecutablePath(path);
    emit executablePathChanged();
    if (!running_)
        setStatusText(available() ? QStringLiteral("后台未运行") : QStringLiteral("未找到 remoteflash_host.exe"));
}

QString HostProcess::resolveExecutable() const {
    return local_->resolvedExecutable();
}

HostProcess::Config HostProcess::makeConfig(int port, int fps, int bitrateMbps, const QString& codec,
                                            const QString& chroma, int monitor, bool adaptive,
                                            const QString& permanentPassword, const QString& relay,
                                            const QString& relayKey, bool forceRelay, int tempPasswordMode) const {
    Config c;
    c.port = port;
    c.fps = fps;
    c.bitrateMbps = bitrateMbps;
    c.codec = codec;
    c.chroma = chroma;
    c.monitor = monitor;
    c.adaptive = adaptive;
    c.permanentPassword = permanentPassword;
    c.relay = relay;
    c.relayKey = relayKey;
    c.forceRelay = forceRelay;
    c.tempPasswordMode = tempPasswordMode;
    return c;
}

bool HostProcess::start(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma, int monitor,
                        bool adaptive, const QString& permanentPassword, const QString& relay, const QString& relayKey,
                        bool forceRelay, int tempPasswordMode) {
    if (running_)
        return true;
    config_ = makeConfig(port, fps, bitrateMbps, codec, chroma, monitor, adaptive, permanentPassword, relay, relayKey,
                         forceRelay, tempPasswordMode);
    wanted_ = true;

    attachService();
    if (serviceMode_ && !serviceBroker_->connected()) {
        // Keep wanted_ set: the broker's reconnect signal re-asserts the start
        // as soon as the pipe is back, instead of silently dropping the share.
        appendLog(QStringLiteral("[界面] 后台服务连接中断，正在重连"));
        setStatusText(QStringLiteral("正在重新连接后台服务"));
        return false;
    }
    if (serviceMode_ && serviceBroker_->connected()) {
        broker_ = serviceBroker_;
        return startOnBroker();
    }
    // A service is installed but would not talk to this process: its pipe is
    // limited to the active console session, so this is an RDP/background
    // session (or a broken service). Do not fall back to a portable host,
    // which would fight the service for the port.
    if (ServiceLink::present()) {
        appendLog(QStringLiteral("[界面] 后台服务不接受此会话（需要与控制台同一会话）"));
        setStatusText(QStringLiteral("后台服务不可用"));
        wanted_ = false;
        return false;
    }
    if (!local_->available()) {
        appendLog(QStringLiteral("[界面] 未找到 remoteflash_host.exe；请确认它与界面程序一起发布"));
        setStatusText(QStringLiteral("未找到 remoteflash_host.exe"));
        wanted_ = false;
        return false;
    }
    broker_ = local_;
    return startOnBroker();
}

bool HostProcess::startOnBroker() {
    const Config& c = config_;
    const bool passwordValid =
        c.permanentPassword.isEmpty() || (c.permanentPassword.size() >= 4 && c.permanentPassword.size() <= 32);
    const bool validCodecAndChroma =
        (c.codec == QStringLiteral("hevc") || c.codec == QStringLiteral("h264")) &&
        (c.chroma == QStringLiteral("420") || c.chroma == QStringLiteral("444") || c.chroma == QStringLiteral("gray"));
    if (c.port <= 0 || c.port > 65535 || c.fps <= 0 || c.fps > 1000 || c.bitrateMbps <= 0 || c.monitor < 0 ||
        !passwordValid || !validCodecAndChroma || c.tempPasswordMode < 0 || c.tempPasswordMode > 1) {
        appendLog(QStringLiteral("[界面] 参数无效，未启动后台"));
        setStatusText(QStringLiteral("参数无效"));
        return false;
    }
    if (!broker_ || !broker_->connected()) {
        appendLog(QStringLiteral("[界面] 后台通道不可用"));
        setStatusText(QStringLiteral("后台未运行"));
        return false;
    }

    remoteflash::service::HostConfig sc;
    sc.wanted = true;
    sc.port = c.port;
    sc.fps = c.fps;
    sc.bitrateMbps = c.bitrateMbps;
    sc.codec = c.codec.toStdString();
    sc.chroma = c.chroma.toStdString();
    sc.monitor = c.monitor;
    sc.adaptive = c.adaptive;
    sc.relay = c.relay.toStdString();
    sc.relayKey = c.relayKey.toStdString();
    sc.forceRelay = c.forceRelay;
    sc.tempPasswordMode = c.tempPasswordMode;

    setPassword(QString());
    setRelayState(0);
    broker_->send(QString::fromStdString(remoteflash::service::serializeStart(sc)));
    if (!c.permanentPassword.isEmpty())
        broker_->send(QStringLiteral("permanent ") + c.permanentPassword);
    appendLog(serviceMode_ ? QStringLiteral("[界面] 后台服务已按当前设置启动后台")
                           : QStringLiteral("[界面] 启动后台进程"));
    setStatusText(QStringLiteral("正在启动后台..."));
    setRunning(true);
    return true;
}

void HostProcess::requestHostElevation() {
    if (remoteflash::elevation::isElevated())
        return;
    // ShellExecute("runas") blocks for the UAC prompt; paint the status first
    // so the user knows why the window is frozen.
    setStatusText(QStringLiteral("正在请求管理员授权..."));
    QTimer::singleShot(50, this, [this] {
        if (remoteflash::elevation::runElevated({QStringLiteral("--elevated-start")})) {
            appendLog(QStringLiteral("[界面] 已通过 UAC 请求启动后台"));
            setStatusText(QStringLiteral("正在启动后台..."));
            return;
        }
        appendLog(QStringLiteral("[界面] 已取消管理员授权，未启动后台"));
        setStatusText(QStringLiteral("需要管理员权限"));
        wanted_ = false;
        setRunning(false);
    });
}

void HostProcess::handleBrokerLine(const QString& line) {
    static const QString prefix = QStringLiteral("@event service ");
    if (line.startsWith(prefix)) {
        handleServiceEvent(line.mid(prefix.size()));
        return;
    }
    handleOutputLine(line);
}

void HostProcess::handleServiceEvent(const QString& value) {
    remoteflash::log::debug("control: service event: %s", value.toUtf8().constData());
    if (value == QStringLiteral("starting")) {
        setRunning(true);
        setStatusText(QStringLiteral("正在启动后台..."));
    } else if (value == QStringLiteral("running")) {
        setRunning(true);
        if (statusText_ == QStringLiteral("正在启动后台..."))
            setStatusText(QStringLiteral("后台已启动"));
    } else if (value == QStringLiteral("waiting-session")) {
        setRunning(true);
        setStatusText(QStringLiteral("等待用户登录会话"));
    } else if (value == QStringLiteral("stopped")) {
        setRunning(false);
        setPassword(QString());
        setRelayState(0);
        setStatusText(QStringLiteral("后台未运行"));
    } else if (value.startsWith(QStringLiteral("exited"))) {
        setRunning(false);
        setPassword(QString());
        setRelayState(0);
        setStatusText(QStringLiteral("后台异常退出，将自动重启"));
        appendLog(QStringLiteral("[界面] 后台进程异常退出，代码 ") + value.mid(7));
    } else if (value.startsWith(QStringLiteral("failed"))) {
        setRunning(false);
        setStatusText(QStringLiteral("后台启动失败"));
        appendLog(QStringLiteral("[界面] ") + value);
    } else if (value == QStringLiteral("error elevation-required")) {
        requestHostElevation();
    } else if (value.startsWith(QStringLiteral("error"))) {
        appendLog(QStringLiteral("[界面] ") + value);
    }
}

void HostProcess::stop() {
    wanted_ = false;
    if (broker_)
        broker_->send(QStringLiteral("stop"));
    if (!running_)
        return;
    appendLog(QStringLiteral("[界面] 停止后台进程"));
    setRunning(false);
    setPassword(QString());
    setRelayState(0);
    setStatusText(QStringLiteral("后台未运行"));
}

void HostProcess::applyConfig(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma,
                              int monitor, bool adaptive, const QString& permanentPassword, const QString& relay,
                              const QString& relayKey, bool forceRelay, int tempPasswordMode) {
    if (!wanted_)
        return;
    Config next = makeConfig(port, fps, bitrateMbps, codec, chroma, monitor, adaptive, permanentPassword, relay,
                             relayKey, forceRelay, tempPasswordMode);
    if (next.sameIgnoringPermanent(config_))
        return;
    appendLog(QStringLiteral("[界面] 设置已变更，重启后台"));
    config_ = next;
    startOnBroker();
}

void HostProcess::rotatePassword() {
    if (broker_)
        broker_->send(QStringLiteral("rotate"));
}

void HostProcess::setPermanentPasswordLive(const QString& password) {
    config_.permanentPassword = password;
    if (!broker_)
        return;
    broker_->send(password.isEmpty() ? QStringLiteral("permanent") : QStringLiteral("permanent ") + password);
}

void HostProcess::setTempPasswordModeLive(int mode) {
    if (mode < 0 || mode > 1)
        return;
    config_.tempPasswordMode = mode;
    if (!broker_)
        return;
    broker_->send(mode == 1 ? QStringLiteral("tempmode daily") : QStringLiteral("tempmode after-use"));
}

void HostProcess::clearLog() {
    logLines_.clear();
    logText_.clear();
    emit logTextChanged();
}

void HostProcess::handleOutputLine(const QString& line) {
    if (line.isEmpty())
        return;

    if (line.startsWith(QStringLiteral("@event "))) {
        const QString body = line.mid(QStringLiteral("@event ").size());
        const int split = body.indexOf(QLatin1Char(' '));
        const QString name = split < 0 ? body : body.left(split);
        const QString value = split < 0 ? QString() : body.mid(split + 1);
        if (name == QStringLiteral("password"))
            setPassword(value);
        else if (name == QStringLiteral("device-id"))
            setDeviceId(value);
        else if (name == QStringLiteral("host-fingerprint"))
            setHostFingerprint(value);
        else if (name == QStringLiteral("relay") && value == QStringLiteral("registering"))
            setRelayState(1);
        else if (name == QStringLiteral("relay") && value == QStringLiteral("registered"))
            setRelayState(2);
        else if (name == QStringLiteral("relay") && value == QStringLiteral("unauthorized"))
            setStatusText(QStringLiteral("中继拒绝了凭据：检查中继密钥或账号登录"));
        else if (name == QStringLiteral("relay") && value == QStringLiteral("id-mismatch"))
            setStatusText(QStringLiteral("设备 ID 已绑定到其他主机身份"));
        else if (name == QStringLiteral("state") && value == QStringLiteral("capturing"))
            setStatusText(QStringLiteral("正在初始化采集"));
        else if (name == QStringLiteral("state") && value == QStringLiteral("listening"))
            setStatusText(QStringLiteral("等待客户端连接"));
        else if (name == QStringLiteral("state") && value == QStringLiteral("connected"))
            setStatusText(QStringLiteral("客户端已连接"));
        else if (name == QStringLiteral("state") && value == QStringLiteral("streaming"))
            setStatusText(QStringLiteral("正在推流"));
        return;
    }
    if (line.startsWith(QStringLiteral("access password:")))
        return;
    appendLog(line);
}

void HostProcess::appendLog(const QString& line) {
    logLines_.prepend(line);
    while (logLines_.size() > 400)
        logLines_.removeLast();
    logText_ = logLines_.join(QLatin1Char('\n'));
    emit logTextChanged();
}

void HostProcess::setRunning(bool running) {
    if (running_ == running)
        return;
    running_ = running;
    emit runningChanged();
}

void HostProcess::setPassword(const QString& password) {
    if (password_ == password)
        return;
    password_ = password;
    emit passwordChanged();
}

void HostProcess::setDeviceId(const QString& id) {
    if (deviceId_ == id)
        return;
    deviceId_ = id;
    emit deviceIdChanged();
}

void HostProcess::setHostFingerprint(const QString& fingerprint) {
    if (hostFingerprint_ == fingerprint)
        return;
    hostFingerprint_ = fingerprint;
    emit hostFingerprintChanged();
}

void HostProcess::setRelayState(int state) {
    if (relayState_ == state)
        return;
    relayState_ = state;
    emit relayStateChanged();
}

void HostProcess::setStatusText(const QString& status) {
    if (statusText_ == status)
        return;
    statusText_ = status;
    emit statusTextChanged();
}
