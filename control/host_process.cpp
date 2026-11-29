#include "host_process.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QRegularExpression>

#include <algorithm>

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
    statusText_ = available() ? QStringLiteral("后台未运行") : QStringLiteral("未找到 remoteflash_host.exe");

    connect(&process_, &QProcess::started, this, [this] {
        setRunning(true);
        setStatusText(QStringLiteral("后台已启动"));
        appendLog(QStringLiteral("[界面] 后台进程已启动"));
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, &HostProcess::readProcessOutput);
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            appendLog(QStringLiteral("[界面] 后台启动失败：%1").arg(process_.errorString()));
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
                if (expectStop_ || (exitStatus == QProcess::NormalExit && exitCode == 0))
                    setStatusText(QStringLiteral("后台未运行"));
                else
                    setStatusText(QStringLiteral("后台异常退出（代码 %1）").arg(exitCode));
                appendLog(QStringLiteral("[界面] 后台进程已退出，代码 %1").arg(exitCode));
                expectStop_ = false;
            });
}

HostProcess::~HostProcess() {
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1000);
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

bool HostProcess::start(int port, int fps, int bitrateMbps, const QString& codec, int monitor, bool adaptive,
                        const QString& permanentPassword, const QString& relay, bool forceRelay, int tempPasswordMode) {
    if (running_ || process_.state() != QProcess::NotRunning)
        return true;

    const bool passwordValid = permanentPassword.isEmpty() || (permanentPassword.size() >= 4 && permanentPassword.size() <= 32);
    if (port <= 0 || port > 65535 || fps <= 0 || fps > 1000 || bitrateMbps <= 0 || monitor < 0 || !passwordValid ||
        (codec != QStringLiteral("hevc") && codec != QStringLiteral("h264")) || tempPasswordMode < 0 || tempPasswordMode > 1) {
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

    QStringList args{QStringLiteral("--port"), QString::number(port), QStringLiteral("--fps"), QString::number(fps),
                     QStringLiteral("--bitrate"), QString::number(bitrateMbps), QStringLiteral("--codec"), codec,
                     QStringLiteral("--monitor"), QString::number(monitor)};
    if (!adaptive)
        args << QStringLiteral("--no-adaptive");
    // No --password here on purpose: the host owns its temporary-password lifecycle
    // (persistence, rotation) and prints it on stdout. The permanent password
    // is the control center's contribution and goes in as --permanent-password.
    if (!permanentPassword.isEmpty())
        args << QStringLiteral("--permanent-password") << permanentPassword;
    args << QStringLiteral("--temp-password-mode")
         << (tempPasswordMode == 1 ? QStringLiteral("daily") : QStringLiteral("after-use"));
    permanentPassword_ = permanentPassword;
    if (!relay.isEmpty())
        args << QStringLiteral("--relay") << relay;
    if (forceRelay)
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

void HostProcess::stop() {
    if (process_.state() == QProcess::NotRunning)
        return;
    expectStop_ = true;
    appendLog(QStringLiteral("[界面] 停止后台进程"));
    process_.kill();
}

void HostProcess::rotatePassword() {
    if (process_.state() == QProcess::NotRunning)
        return;
    process_.write("rotate\n");
}

void HostProcess::setPermanentPasswordLive(const QString& password) {
    permanentPassword_ = password;
    if (process_.state() == QProcess::NotRunning)
        return;
    if (password.isEmpty())
        process_.write("permanent\n");
    else
        process_.write("permanent " + password.toUtf8() + "\n");
}

void HostProcess::setTempPasswordModeLive(int mode) {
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
        handleOutputLine(QString::fromLocal8Bit(process_.readLine()).trimmed());
}

void HostProcess::handleOutputLine(const QString& line) {
    if (line.isEmpty())
        return;
    appendLog(line);

    static const QRegularExpression passwordRe(QStringLiteral("access password: ([a-z0-9]{6})"));
    const auto passwordMatch = passwordRe.match(line);
    if (passwordMatch.hasMatch())
        setPassword(passwordMatch.captured(1));

    static const QRegularExpression idRe(QStringLiteral("device id: (\\d{9})"));
    const auto idMatch = idRe.match(line);
    if (idMatch.hasMatch())
        setDeviceId(idMatch.captured(1));

    if (line.startsWith(QStringLiteral("registering with relay")))
        setRelayState(1);
    else if (line.startsWith(QStringLiteral("registered id ")))
        setRelayState(2);

    if (line.startsWith(QStringLiteral("capturing ")))
        setStatusText(QStringLiteral("正在初始化采集"));
    else if (line.startsWith(QStringLiteral("listening on UDP")))
        setStatusText(QStringLiteral("等待客户端连接"));
    else if (line.startsWith(QStringLiteral("client connected")))
        setStatusText(QStringLiteral("客户端已连接"));
    else if (line.startsWith(QStringLiteral("streaming ")))
        setStatusText(QStringLiteral("正在推流"));
    else if (line.startsWith(QStringLiteral("client timed out")))
        setStatusText(QStringLiteral("等待客户端连接"));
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
