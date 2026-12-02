#include "host_process.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QNetworkInterface>

#include <algorithm>
#include <iterator>

#include "child_job.h"
#include "elevation.h"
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

constexpr int kBackoffs[] = {1, 2, 4, 8, 16, 30};

}  // namespace

HostProcess::HostProcess(QObject* parent) : QObject(parent) {
    restartTimer_.setSingleShot(true);
    killTimer_.setSingleShot(true);
    stableTimer_.setSingleShot(true);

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
    statusText_ = available() ? QStringLiteral("后台未运行") : QStringLiteral("未找到 remoteflash_host.exe");

    service_ = new ServiceLink(this);
    connect(service_, &ServiceLink::lineReceived, this, &HostProcess::handleServiceLine);
    connect(service_, &ServiceLink::disconnected, this, [this] {
        if (serviceMode_)
            appendLog(QStringLiteral("[界面] 后台服务连接已断开，正在重连"));
    });
    // The service keeps running while the control center is closed (that is the
    // whole point of pre-login control), so keep trying to reattach to it.
    serviceWatchTimer_.setInterval(2000);
    connect(&serviceWatchTimer_, &QTimer::timeout, this, [this] {
        if (!serviceMode_ || service_->connected())
            return;
        if (!service_->connectToService(200))
            return;
        appendLog(QStringLiteral("[界面] 已重新连接到后台服务"));
        // The service stops the host when the last control center disconnects,
        // so a reattached control center re-asserts the configuration.
        if (wanted_)
            startServiceMode(config_);
    });
    QTimer::singleShot(0, this, &HostProcess::attachService);

    connect(&restartTimer_, &QTimer::timeout, this, [this] {
        if (wanted_ && process_.state() == QProcess::NotRunning)
            launch(config_);
    });
    connect(&killTimer_, &QTimer::timeout, this, [this] {
        if (process_.state() != QProcess::NotRunning)
            process_.kill();
    });
    connect(&stableTimer_, &QTimer::timeout, this, [this] { backoffIndex_ = 0; });

    connect(&process_, &QProcess::started, this, [this] {
        if (!remoteflash::assignToKillOnCloseJob(process_.processId()))
            remoteflash::log::warn("control: failed to assign host process %lld to kill-on-close job",
                                   static_cast<long long>(process_.processId()));
        setRunning(true);
        setStatusText(QStringLiteral("后台已启动"));
        appendLog(QStringLiteral("[界面] 后台进程已启动"));
        stableTimer_.start(60'000);
        if (!permanentPassword_.isEmpty())
            process_.write("permanent " + permanentPassword_.toUtf8() + "\n");
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, &HostProcess::readProcessOutput);
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            appendLog(QStringLiteral("[界面] 后台启动失败：%1").arg(process_.errorString()));
            wanted_ = false;
            restartTimer_.stop();
            setRunning(false);
            setStatusText(QStringLiteral("后台启动失败"));
        }
    });
    connect(&process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus exitStatus) {
                readProcessOutput();
                setRunning(false);
                setPassword(QString());
                setRelayState(0);
                stableTimer_.stop();
                killTimer_.stop();

                if (restartingForConfig_) {
                    restartingForConfig_ = false;
                    expectStop_ = false;
                    appendLog(QStringLiteral("[界面] 后台进程已退出，代码 %1").arg(exitCode));
                    if (wanted_)
                        launch(pendingConfig_);
                    return;
                }

                if (wanted_ && !expectStop_) {
                    const int delay = kBackoffs[std::min(backoffIndex_, static_cast<int>(std::size(kBackoffs)) - 1)];
                    backoffIndex_ = std::min(backoffIndex_ + 1, static_cast<int>(std::size(kBackoffs)) - 1);
                    setStatusText(QStringLiteral("后台异常退出（代码 %1），%2 秒后重启").arg(exitCode).arg(delay));
                    appendLog(QStringLiteral("[界面] 后台进程异常退出，代码 %1，%2 秒后重启").arg(exitCode).arg(delay));
                    restartTimer_.start(delay * 1000);
                } else {
                    if (expectStop_ || (exitStatus == QProcess::NormalExit && exitCode == 0))
                        setStatusText(QStringLiteral("后台未运行"));
                    else
                        setStatusText(QStringLiteral("后台异常退出（代码 %1）").arg(exitCode));
                    appendLog(QStringLiteral("[界面] 后台进程已退出，代码 %1").arg(exitCode));
                }
                expectStop_ = false;
            });
}

HostProcess::~HostProcess() {
    restartTimer_.stop();
    killTimer_.stop();
    // In service mode the host belongs to the service and must survive this
    // control center exiting; only the pipe connection goes away.
    if (serviceMode_)
        return;
    if (process_.state() != QProcess::NotRunning) {
        process_.write("quit\n");
        if (!process_.waitForFinished(1500)) {
            process_.kill();
            process_.waitForFinished(1000);
        }
    }
}

bool HostProcess::available() const {
    if (ServiceLink::present())
        return true;
    return !resolveExecutable().isEmpty();
}

void HostProcess::attachService() {
    if (serviceMode_ || !ServiceLink::present())
        return;
    if (!service_->connectToService(300))
        return;
    serviceMode_ = true;
    serviceWatchTimer_.start();
    appendLog(QStringLiteral("[界面] 已连接到后台服务（服务模式）"));
    remoteflash::log::info("control: attached to remoteflash service");
    emit serviceModeChanged();
    emit executablePathChanged();
}

void HostProcess::setExecutablePath(const QString& path) {
    if (executableOverride_ == path)
        return;
    executableOverride_ = path;
    emit executablePathChanged();
    if (!running_)
        setStatusText(available() ? QStringLiteral("后台未运行") : QStringLiteral("未找到 remoteflash_host.exe"));
}

QString HostProcess::resolveExecutable() const {
    if (!executableOverride_.isEmpty() && QFileInfo::exists(executableOverride_))
        return QFileInfo(executableOverride_).absoluteFilePath();

    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates{
        appDir.filePath(QStringLiteral("remoteflash_host.exe")),
        appDir.filePath(QStringLiteral("../host/remoteflash_host.exe")),
        appDir.filePath(QStringLiteral("../bin/remoteflash_host.exe")),
        appDir.filePath(QStringLiteral("../../host/remoteflash_host.exe")),
    };
    for (const QString& candidate : candidates)
        if (QFileInfo::exists(candidate))
            return QFileInfo(candidate).absoluteFilePath();
    return {};
}

namespace {

bool validCodecAndChroma(const QString& codec, const QString& chroma) {
    return (codec == QStringLiteral("hevc") || codec == QStringLiteral("h264")) &&
           (chroma == QStringLiteral("420") || chroma == QStringLiteral("444") || chroma == QStringLiteral("gray"));
}

}  // namespace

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

bool HostProcess::launch(const Config& c) {
    const bool passwordValid =
        c.permanentPassword.isEmpty() || (c.permanentPassword.size() >= 4 && c.permanentPassword.size() <= 32);
    if (c.port <= 0 || c.port > 65535 || c.fps <= 0 || c.fps > 1000 || c.bitrateMbps <= 0 || c.monitor < 0 ||
        !passwordValid || !validCodecAndChroma(c.codec, c.chroma) || c.tempPasswordMode < 0 || c.tempPasswordMode > 1) {
        appendLog(QStringLiteral("[界面] 参数无效，未启动后台"));
        setStatusText(QStringLiteral("参数无效"));
        return false;
    }

    const QString exe = resolveExecutable();
    if (exe.isEmpty()) {
        appendLog(QStringLiteral("[界面] 未找到 remoteflash_host.exe；请确认它与界面程序一起发布"));
        setStatusText(QStringLiteral("未找到 remoteflash_host.exe"));
        return false;
    }

    QStringList args{QStringLiteral("--port"),    QString::number(c.port),
                     QStringLiteral("--fps"),     QString::number(c.fps),
                     QStringLiteral("--bitrate"), QString::number(c.bitrateMbps),
                     QStringLiteral("--codec"),   c.codec,
                     QStringLiteral("--chroma"),  c.chroma,
                     QStringLiteral("--monitor"), QString::number(c.monitor)};
    if (!c.adaptive)
        args << QStringLiteral("--no-adaptive");
    args << QStringLiteral("--temp-password-mode")
         << (c.tempPasswordMode == 1 ? QStringLiteral("daily") : QStringLiteral("after-use"));
    permanentPassword_ = c.permanentPassword;
    if (!c.relay.isEmpty())
        args << QStringLiteral("--relay") << c.relay;
    if (!c.relayKey.isEmpty())
        args << QStringLiteral("--relay-key") << c.relayKey;
    if (c.forceRelay)
        args << QStringLiteral("--force-relay");

    setPassword(QString());
    expectStop_ = false;
    process_.setProgram(exe);
    process_.setArguments(args);
    process_.setProcessChannelMode(QProcess::MergedChannels);
    setStatusText(QStringLiteral("正在启动后台..."));
    QStringList logArgs = args;
    for (int i = 0; i + 1 < logArgs.size(); ++i) {
        if (logArgs[i] == QStringLiteral("--relay-key"))
            logArgs[i + 1] = QStringLiteral("***");
    }
    appendLog(QStringLiteral("[界面] 启动后台：%1 %2").arg(exe, logArgs.join(QLatin1Char(' '))));
    setRelayState(0);
    process_.start();
    return true;
}

bool HostProcess::start(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma, int monitor,
                        bool adaptive, const QString& permanentPassword, const QString& relay, const QString& relayKey,
                        bool forceRelay, int tempPasswordMode) {
    if (running_ || process_.state() != QProcess::NotRunning)
        return true;
    restartTimer_.stop();
    restartingForConfig_ = false;
    config_ = makeConfig(port, fps, bitrateMbps, codec, chroma, monitor, adaptive, permanentPassword, relay, relayKey,
                         forceRelay, tempPasswordMode);
    wanted_ = true;
    attachService();
    if (serviceMode_ && service_->connected())
        return startServiceMode(config_);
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
    return launch(config_);
}

bool HostProcess::startServiceMode(const Config& c) {
    const bool passwordValid =
        c.permanentPassword.isEmpty() || (c.permanentPassword.size() >= 4 && c.permanentPassword.size() <= 32);
    if (c.port <= 0 || c.port > 65535 || c.fps <= 0 || c.fps > 1000 || c.bitrateMbps <= 0 || c.monitor < 0 ||
        !passwordValid || !validCodecAndChroma(c.codec, c.chroma) || c.tempPasswordMode < 0 || c.tempPasswordMode > 1) {
        appendLog(QStringLiteral("[界面] 参数无效，未启动后台"));
        setStatusText(QStringLiteral("参数无效"));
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

    permanentPassword_ = c.permanentPassword;
    expectStop_ = false;
    setPassword(QString());
    setRelayState(0);
    sendServiceCommand(QString::fromStdString(remoteflash::service::serializeStart(sc)));
    if (!c.permanentPassword.isEmpty())
        sendServiceCommand(QStringLiteral("permanent ") + c.permanentPassword);
    appendLog(QStringLiteral("[界面] 后台服务已按当前设置启动后台"));
    setStatusText(QStringLiteral("正在启动后台（服务模式）"));
    setRunning(true);
    return true;
}

void HostProcess::sendServiceCommand(const QString& line) {
    service_->send(line);
}

void HostProcess::handleServiceLine(const QString& line) {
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
        setStatusText(QStringLiteral("正在启动后台（服务模式）"));
    } else if (value == QStringLiteral("running")) {
        setRunning(true);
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
        setStatusText(QStringLiteral("后台异常退出，服务将自动重启"));
        appendLog(QStringLiteral("[界面] ") + value);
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

void HostProcess::gracefulStop() {
    expectStop_ = true;
    process_.write("quit\n");
    killTimer_.start(2000);
}

void HostProcess::stop() {
    wanted_ = false;
    restartingForConfig_ = false;
    restartTimer_.stop();
    if (serviceMode_ && service_->connected()) {
        appendLog(QStringLiteral("[界面] 停止后台进程"));
        sendServiceCommand(QStringLiteral("stop"));
        expectStop_ = true;
        setRunning(false);
        setPassword(QString());
        setRelayState(0);
        setStatusText(QStringLiteral("后台未运行"));
        return;
    }
    if (process_.state() == QProcess::NotRunning)
        return;
    appendLog(QStringLiteral("[界面] 停止后台进程"));
    gracefulStop();
}

void HostProcess::applyConfig(int port, int fps, int bitrateMbps, const QString& codec, const QString& chroma,
                              int monitor, bool adaptive, const QString& permanentPassword, const QString& relay,
                              const QString& relayKey, bool forceRelay, int tempPasswordMode) {
    if (!wanted_)
        return;
    Config next = makeConfig(port, fps, bitrateMbps, codec, chroma, monitor, adaptive, permanentPassword, relay,
                             relayKey, forceRelay, tempPasswordMode);
    if (serviceMode_ && service_->connected()) {
        if (next.sameIgnoringPermanent(config_))
            return;
        appendLog(QStringLiteral("[界面] 设置已变更，重启后台"));
        config_ = next;
        pendingConfig_ = next;
        startServiceMode(next);
        return;
    }
    if (process_.state() == QProcess::NotRunning)
        return;
    if (next.sameIgnoringPermanent(config_))
        return;
    appendLog(QStringLiteral("[界面] 设置已变更，重启后台"));
    pendingConfig_ = next;
    config_ = next;
    restartingForConfig_ = true;
    gracefulStop();
}

void HostProcess::rotatePassword() {
    if (serviceMode_ && service_->connected()) {
        sendServiceCommand(QStringLiteral("rotate"));
        return;
    }
    if (process_.state() == QProcess::NotRunning)
        return;
    process_.write("rotate\n");
}

void HostProcess::setPermanentPasswordLive(const QString& password) {
    permanentPassword_ = password;
    config_.permanentPassword = password;
    if (serviceMode_ && service_->connected()) {
        sendServiceCommand(password.isEmpty() ? QStringLiteral("permanent") : QStringLiteral("permanent ") + password);
        return;
    }
    if (process_.state() == QProcess::NotRunning)
        return;
    if (password.isEmpty())
        process_.write("permanent\n");
    else
        process_.write("permanent " + password.toUtf8() + "\n");
}

void HostProcess::setTempPasswordModeLive(int mode) {
    config_.tempPasswordMode = mode;
    if (mode < 0 || mode > 1)
        return;
    if (serviceMode_ && service_->connected()) {
        sendServiceCommand(mode == 1 ? QStringLiteral("tempmode daily") : QStringLiteral("tempmode after-use"));
        return;
    }
    if (process_.state() == QProcess::NotRunning)
        return;
    process_.write(mode == 1 ? "tempmode daily\n" : "tempmode after-use\n");
}

void HostProcess::clearLog() {
    logLines_.clear();
    logText_.clear();
    emit logTextChanged();
}

void HostProcess::readProcessOutput() {
    while (process_.canReadLine())
        handleOutputLine(QString::fromUtf8(process_.readLine()).trimmed());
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
