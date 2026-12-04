#include "host_broker.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <algorithm>
#include <iterator>

#include "child_job.h"
#include "remoteflash/log.h"
#include "service_link.h"

namespace {

constexpr int kBackoffs[] = {1, 2, 4, 8, 16, 30};

QStringList toStringList(const std::vector<std::string>& args) {
    QStringList out;
    out.reserve(static_cast<qsizetype>(args.size()));
    for (const std::string& arg : args)
        out.append(QString::fromStdString(arg));
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Portable in-process broker
// ---------------------------------------------------------------------------

LocalHostBroker::LocalHostBroker(QObject* parent) : HostBroker(parent) {
    restartTimer_.setSingleShot(true);
    killTimer_.setSingleShot(true);
    stableTimer_.setSingleShot(true);

    connect(&restartTimer_, &QTimer::timeout, this, [this] {
        if (!wanted_ || process_.state() != QProcess::NotRunning)
            return;
        reportEvent(QStringLiteral("starting"));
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
        report(QStringLiteral("[界面] 后台进程已启动"));
        reportEvent(QStringLiteral("running"));
        stableTimer_.start(60'000);
        // The service applies the stored permanent password after every host
        // start; the portable broker mirrors that so a crash restart keeps it.
        if (!permanent_.isEmpty())
            process_.write("permanent " + permanent_.toUtf8() + "\n");
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] {
        while (process_.canReadLine())
            report(QString::fromUtf8(process_.readLine()).trimmed());
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        report(QStringLiteral("[界面] 后台启动失败：%1").arg(process_.errorString()));
        wanted_ = false;
        restartTimer_.stop();
        reportEvent(QStringLiteral("failed %1").arg(process_.errorString()));
    });
    connect(&process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            &LocalHostBroker::handleExit);
}

LocalHostBroker::~LocalHostBroker() {
    wanted_ = false;
    restartTimer_.stop();
    killTimer_.stop();
    stableTimer_.stop();
    if (process_.state() == QProcess::NotRunning)
        return;
    process_.write("quit\n");
    if (!process_.waitForFinished(1500)) {
        process_.kill();
        process_.waitForFinished(1000);
    }
}

void LocalHostBroker::setExecutablePath(const QString& path) {
    executableOverride_ = path;
}

bool LocalHostBroker::available() const {
    return !resolvedExecutable().isEmpty();
}

QString LocalHostBroker::resolvedExecutable() const {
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

void LocalHostBroker::send(const QString& line) {
    if (line == QStringLiteral("start") || line.startsWith(QStringLiteral("start "))) {
        remoteflash::service::HostConfig next;
        if (!remoteflash::service::parseStart(line.toStdString(), next)) {
            reportEvent(QStringLiteral("error invalid-start"));
            return;
        }
        const bool argsChanged = !config_.sameHostArgs(next);
        config_ = next;
        config_.wanted = true;
        wanted_ = true;
        if (process_.state() != QProcess::NotRunning) {
            if (!argsChanged)
                return;
            // The service restarts its host for a config change; do the same
            // through one graceful stdin quit and relaunch from the new config.
            reportEvent(QStringLiteral("starting"));
            restartingForConfig_ = true;
            stopHost(true);
            return;
        }
        restartTimer_.stop();
        reportEvent(QStringLiteral("starting"));
        launch(config_);
        return;
    }
    if (line == QStringLiteral("stop")) {
        wanted_ = false;
        config_.wanted = false;
        if (process_.state() == QProcess::NotRunning) {
            restartTimer_.stop();
            killTimer_.stop();
            reportEvent(QStringLiteral("stopped"));
            return;
        }
        stopHost(true);
        return;
    }
    if (line == QStringLiteral("rotate")) {
        writeHost(QStringLiteral("rotate\n"));
        return;
    }
    if (line == QStringLiteral("permanent")) {
        permanent_.clear();
        writeHost(QStringLiteral("permanent\n"));
        return;
    }
    if (line.startsWith(QStringLiteral("permanent "))) {
        permanent_ = line.mid(10);
        writeHost(QStringLiteral("permanent ") + permanent_ + QLatin1Char('\n'));
        return;
    }
    if (line == QStringLiteral("tempmode after-use") || line == QStringLiteral("tempmode daily")) {
        config_.tempPasswordMode = line.endsWith(QStringLiteral("daily")) ? 1 : 0;
        writeHost(line + QLatin1Char('\n'));
    }
}

void LocalHostBroker::launch(const remoteflash::service::HostConfig& config) {
    const QString exe = resolvedExecutable();
    if (exe.isEmpty()) {
        report(QStringLiteral("[界面] 未找到 remoteflash_host.exe；请确认它与界面程序一起发布"));
        wanted_ = false;
        reportEvent(QStringLiteral("failed remoteflash_host.exe missing"));
        return;
    }
    process_.setProgram(exe);
    process_.setArguments(toStringList(remoteflash::service::hostArgs(config)));
    process_.setProcessChannelMode(QProcess::MergedChannels);
    process_.start();
}

void LocalHostBroker::stopHost(bool graceful) {
    expectStop_ = true;
    if (graceful)
        process_.write("quit\n");
    killTimer_.start(2000);
}

void LocalHostBroker::writeHost(const QString& line) {
    if (process_.state() == QProcess::Running)
        process_.write(line.toUtf8());
}

void LocalHostBroker::handleExit(int code, QProcess::ExitStatus) {
    while (process_.canReadLine())
        report(QString::fromUtf8(process_.readLine()).trimmed());

    killTimer_.stop();
    stableTimer_.stop();

    if (restartingForConfig_) {
        restartingForConfig_ = false;
        expectStop_ = false;
        report(QStringLiteral("[界面] 后台进程已退出，代码 %1").arg(code));
        if (wanted_)
            launch(config_);
        return;
    }

    if (wanted_ && !expectStop_) {
        const int delay = kBackoffs[std::min(backoffIndex_, static_cast<int>(std::size(kBackoffs)) - 1)];
        backoffIndex_ = std::min(backoffIndex_ + 1, static_cast<int>(std::size(kBackoffs)) - 1);
        report(QStringLiteral("[界面] 后台进程异常退出，%1 秒后重启").arg(delay));
        reportEvent(QStringLiteral("exited %1").arg(code));
        restartTimer_.start(delay * 1000);
    } else if (!wanted_) {
        reportEvent(QStringLiteral("stopped"));
    }
    expectStop_ = false;
}

void LocalHostBroker::report(const QString& line) {
    if (!line.isEmpty())
        emit lineReceived(line);
}

void LocalHostBroker::reportEvent(const QString& value) {
    emit lineReceived(QStringLiteral("@event service ") + value);
}

// ---------------------------------------------------------------------------
// Service broker
// ---------------------------------------------------------------------------

ServiceHostBroker::ServiceHostBroker(QObject* parent) : HostBroker(parent), link_(new ServiceLink(this)) {
    connect(link_, &ServiceLink::lineReceived, this, &HostBroker::lineReceived);
    connect(link_, &ServiceLink::disconnected, this, [this] {
        emit disconnected();
        // The service keeps running (and owns the host) while this control
        // center is away; keep trying to reattach for the whole lifetime.
        if (attached_ && !watch_.isActive())
            watch_.start();
    });
    watch_.setInterval(2000);
    connect(&watch_, &QTimer::timeout, this, [this] {
        if (!attached_ || link_->connected())
            return;
        if (!link_->connectToService(200))
            return;
        emit reconnected();
    });
}

bool ServiceHostBroker::available() const {
    return ServiceLink::present();
}

bool ServiceHostBroker::connected() const {
    return link_->connected();
}

bool ServiceHostBroker::open() {
    if (link_->connected()) {
        attached_ = true;
        if (!watch_.isActive())
            watch_.start();
        return true;
    }
    if (!ServiceLink::present())
        return false;
    if (!link_->connectToService(300))
        return false;
    attached_ = true;
    watch_.start();
    return true;
}

void ServiceHostBroker::send(const QString& line) {
    if (link_->connected())
        link_->send(line);
}
