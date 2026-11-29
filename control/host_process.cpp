#include "host_process.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QNetworkInterface>

#include <algorithm>
#include <iterator>

#include "child_job.h"
#include "remoteflash/log.h"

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
    if (process_.state() != QProcess::NotRunning) {
        process_.write("quit\n");
        if (!process_.waitForFinished(1500)) {
            process_.kill();
            process_.waitForFinished(1000);
        }
    }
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

HostProcess::Config HostProcess::makeConfig(int port, int fps, int bitrateMbps, const QString& codec, int monitor,
                                            bool adaptive, const QString& permanentPassword, const QString& relay,
                                            bool forceRelay, int tempPasswordMode) const {
    Config c;
    c.port = port;
    c.fps = fps;
    c.bitrateMbps = bitrateMbps;
    c.codec = codec;
    c.monitor = monitor;
    c.adaptive = adaptive;
    c.permanentPassword = permanentPassword;
    c.relay = relay;
    c.forceRelay = forceRelay;
    c.tempPasswordMode = tempPasswordMode;
    return c;
}

bool HostProcess::launch(const Config& c) {
    const bool passwordValid = c.permanentPassword.isEmpty() || (c.permanentPassword.size() >= 4 && c.permanentPassword.size() <= 32);
    if (c.port <= 0 || c.port > 65535 || c.fps <= 0 || c.fps > 1000 || c.bitrateMbps <= 0 || c.monitor < 0 || !passwordValid ||
        (c.codec != QStringLiteral("hevc") && c.codec != QStringLiteral("h264")) || c.tempPasswordMode < 0 || c.tempPasswordMode > 1) {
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

    QStringList args{QStringLiteral("--port"), QString::number(c.port), QStringLiteral("--fps"), QString::number(c.fps),
                     QStringLiteral("--bitrate"), QString::number(c.bitrateMbps), QStringLiteral("--codec"), c.codec,
                     QStringLiteral("--monitor"), QString::number(c.monitor)};
    if (!c.adaptive)
        args << QStringLiteral("--no-adaptive");
    args << QStringLiteral("--temp-password-mode")
         << (c.tempPasswordMode == 1 ? QStringLiteral("daily") : QStringLiteral("after-use"));
    permanentPassword_ = c.permanentPassword;
    if (!c.relay.isEmpty())
        args << QStringLiteral("--relay") << c.relay;
    if (c.forceRelay)
        args << QStringLiteral("--force-relay");

    setPassword(QString());
    expectStop_ = false;
    process_.setProgram(exe);
    process_.setArguments(args);
    process_.setProcessChannelMode(QProcess::MergedChannels);
    setStatusText(QStringLiteral("正在启动后台..."));
    appendLog(QStringLiteral("[界面] 启动后台：%1 %2").arg(exe, args.join(QLatin1Char(' '))));
    setRelayState(0);
    process_.start();
    return true;
}

bool HostProcess::start(int port, int fps, int bitrateMbps, const QString& codec, int monitor, bool adaptive,
                        const QString& permanentPassword, const QString& relay, bool forceRelay, int tempPasswordMode) {
    if (running_ || process_.state() != QProcess::NotRunning)
        return true;
    restartTimer_.stop();
    restartingForConfig_ = false;
    config_ = makeConfig(port, fps, bitrateMbps, codec, monitor, adaptive, permanentPassword, relay, forceRelay,
                         tempPasswordMode);
    wanted_ = true;
    return launch(config_);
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
    if (process_.state() == QProcess::NotRunning)
        return;
    appendLog(QStringLiteral("[界面] 停止后台进程"));
    gracefulStop();
}

void HostProcess::applyConfig(int port, int fps, int bitrateMbps, const QString& codec, int monitor, bool adaptive,
                              const QString& permanentPassword, const QString& relay, bool forceRelay,
                              int tempPasswordMode) {
    if (!wanted_ || process_.state() == QProcess::NotRunning)
        return;
    Config next = makeConfig(port, fps, bitrateMbps, codec, monitor, adaptive, permanentPassword, relay, forceRelay,
                             tempPasswordMode);
    if (next.sameIgnoringPermanent(config_))
        return;
    appendLog(QStringLiteral("[界面] 设置已变更，重启后台"));
    pendingConfig_ = next;
    config_ = next;
    restartingForConfig_ = true;
    gracefulStop();
}

void HostProcess::rotatePassword() {
    if (process_.state() == QProcess::NotRunning)
        return;
    process_.write("rotate\n");
}

void HostProcess::setPermanentPasswordLive(const QString& password) {
    permanentPassword_ = password;
    config_.permanentPassword = password;
    if (process_.state() == QProcess::NotRunning)
        return;
    if (password.isEmpty())
        process_.write("permanent\n");
    else
        process_.write("permanent " + password.toUtf8() + "\n");
}

void HostProcess::setTempPasswordModeLive(int mode) {
    config_.tempPasswordMode = mode;
    if (process_.state() == QProcess::NotRunning || mode < 0 || mode > 1)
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
