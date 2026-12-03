#include "session_launcher.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTimer>

#include <algorithm>

#include "child_job.h"
#include "remoteflash/log.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

SessionLauncher::SessionLauncher(QObject* parent) : QAbstractListModel(parent) {}

SessionLauncher::~SessionLauncher() {
    // Detach the removal handlers first: a process exiting during teardown
    // would otherwise fire finished(), which mutates sessions_ out from
    // under the loops below.
    for (auto& s : sessions_) {
        s.process->disconnect(this);
        delete s.ticketTimer;  // stop refresh callbacks before teardown
        s.ticketTimer = nullptr;
        if (!s.ownedTicketPath.isEmpty())
            QFile::remove(s.ownedTicketPath);
    }
    closeAll();
    QElapsedTimer timer;
    timer.start();
    for (auto& s : sessions_) {
        const int remaining = static_cast<int>(std::max<qint64>(0, 1500 - timer.elapsed()));
        if (remaining <= 0)
            break;
        s.process->waitForFinished(remaining);
    }
    for (auto& s : sessions_) {
        if (s.process->state() != QProcess::NotRunning) {
            s.process->kill();
            s.process->waitForFinished(500);
        }
    }
}

int SessionLauncher::rowCount(const QModelIndex&) const {
    return static_cast<int>(sessions_.size());
}

void SessionLauncher::setAccountClient(AccountClient* account) {
    if (account_ == account)
        return;
    account_ = account;
    emit accountChanged();
}

QVariant SessionLauncher::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= sessions_.size())
        return {};
    const auto& s = sessions_.at(index.row());
    if (role == TargetRole)
        return s.target;
    if (role == KeyRole)
        return s.skey;
    return {};
}

QHash<int, QByteArray> SessionLauncher::roleNames() const {
    return {{TargetRole, "target"}, {KeyRole, "skey"}};
}

bool SessionLauncher::launch(const QString& target, const QString& host, int port, const QString& password,
                             const QString& relay, const QString& relayKey, const QString& accountTicket,
                             const QString& deviceId, bool forceRelay, bool refreshTicket) {
    const QString skey = (!deviceId.isEmpty() ? QStringLiteral("id:") : QStringLiteral("ip:")) + target;
    for (int i = 0; i < sessions_.size(); ++i) {
        if (sessions_[i].skey == skey) {
            raise(i);
            return false;
        }
    }

    QStringList args{QStringLiteral("--password-stdin"), QStringLiteral("--port"), QString::number(port)};
    if (!deviceId.isEmpty())
        args << QStringLiteral("--id") << deviceId;
    else
        args << QStringLiteral("--host") << host;
    if (!relay.isEmpty())
        args << QStringLiteral("--relay") << relay;
    if (!relayKey.isEmpty())
        args << QStringLiteral("--relay-key") << relayKey;
    if (!accountTicket.isEmpty())
        args << QStringLiteral("--account-ticket") << accountTicket;
    if (forceRelay)
        args << QStringLiteral("--force-relay");

    // remoteflash_client.exe is the pure session process; it sits next to remoteflash.
    auto* process = new QProcess(this);
    process->setProgram(QCoreApplication::applicationDirPath() + QStringLiteral("/remoteflash_client.exe"));
    process->setArguments(args);
    process->setProcessChannelMode(QProcess::MergedChannels);

    const int row = static_cast<int>(sessions_.size());
    beginInsertRows({}, row, row);
    sessions_.append(
        {process, target, skey, nullptr, false, 0, deviceId, nullptr, refreshTicket ? accountTicket : QString()});
    endInsertRows();
    emit countChanged();
    // Only account-ticket sessions can be re-authorized; access-key and
    // direct sessions have no account to refresh or revoke.
    if (refreshTicket && account_ && !accountTicket.isEmpty() && !deviceId.isEmpty())
        startTicketRefresh(process, deviceId);

    connect(process, &QProcess::started, this, [this, process, password] {
        if (!remoteflash::assignToKillOnCloseJob(process->processId()))
            remoteflash::log::warn("control: failed to assign session process %lld to kill-on-close job",
                                   static_cast<long long>(process->processId()));
        process->write(password.toUtf8() + "\n");
        process->closeWriteChannel();
    });
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] { readSessionOutput(process); });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        const int row = indexOf(process);
        const QString failedTarget = row >= 0 ? sessions_[row].target : QString();
        const QString reason = process->errorString();
        removeProcess(process, row);
        emit launchFailed(failedTarget, reason);
    });
    connect(process, &QProcess::finished, this, [this, process] { finishSession(process); });
    process->start();
    return true;
}

void SessionLauncher::raise(int index) {
    if (index < 0 || index >= sessions_.size())
        return;
#ifdef Q_OS_WIN
    HWND hwnd = static_cast<HWND>(windowForProcess(sessions_[index]));
    if (!hwnd)
        return;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    // The control center is in the foreground when the user clicks, which
    // is exactly the case Windows allows a foreground transfer for.
    SetForegroundWindow(hwnd);
#else
    Q_UNUSED(index);
#endif
}

void SessionLauncher::closeAt(int index) {
    if (index < 0 || index >= sessions_.size())
        return;
#ifdef Q_OS_WIN
    if (HWND hwnd = static_cast<HWND>(windowForProcess(sessions_[index]))) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);  // graceful: lets the session release keys
        return;
    }
#endif
    sessions_[index].process->kill();
}

void SessionLauncher::closeAll() {
    for (int i = sessions_.size() - 1; i >= 0; --i)
        closeAt(i);
}

void SessionLauncher::startTicketRefresh(QProcess* process, const QString& deviceId) {
    auto* timer = new QTimer(process);  // dies with the session process object
    timer->setTimerType(Qt::VeryCoarseTimer);
    timer->setInterval(ticketRefreshIntervalMs());
    // ticketFor() runs a nested event loop, so the process (and its row) can
    // disappear while the refresh is in flight. Track it with a QPointer and
    // re-find the row after every call.
    const QPointer<QProcess> guard(process);
    connect(timer, &QTimer::timeout, this, [this, guard, deviceId] {
        QProcess* proc = guard.data();
        int row = proc ? indexOf(proc) : -1;
        if (row < 0)
            return;
        const QString path = account_ ? account_->ticketFor(deviceId) : QString();
        row = proc ? indexOf(proc) : -1;
        if (row < 0)
            return;
        if (path.isEmpty()) {
            const int status = account_ ? account_->ticketFailureStatus() : 0;
            if (status == 401 || status == 403 || status == 404) {
                // Disabled account, deleted/revoked device or a signed-out
                // control center: end the established session too.
                remoteflash::log::warn("control: account revoked for %s (%d), closing session\n",
                                       deviceId.toStdString().c_str(), status);
                closeAt(row);
            } else {
                // Transient network/server error: the current ticket may
                // still be valid, so keep the session and retry soon.
                remoteflash::log::info("control: account ticket refresh failed for %s (%d), retrying\n",
                                       deviceId.toStdString().c_str(), status);
                if (sessions_[row].ticketTimer)
                    sessions_[row].ticketTimer->setInterval(60 * 1000);
            }
            return;
        }
        if (sessions_[row].ticketTimer)
            sessions_[row].ticketTimer->setInterval(ticketRefreshIntervalMs());
    });
    if (const int row = indexOf(process); row >= 0)
        sessions_[row].ticketTimer = timer;
    timer->start();
}

int SessionLauncher::ticketRefreshIntervalMs() const {
    // Refresh at a third of the lifetime (the server's --ticket-ttl) and at
    // least every five minutes, which also bounds how long a disabled
    // account keeps an established session. The floor keeps a tiny
    // configured TTL from spinning.
    const int ttl = account_ && account_->ticketTtlSecs() > 0 ? account_->ticketTtlSecs() : 3600;
    return std::clamp(ttl / 3, 15, 300) * 1000;
}

int SessionLauncher::indexOf(QProcess* process) const {
    for (int i = 0; i < sessions_.size(); ++i)
        if (sessions_[i].process == process)
            return i;
    return -1;
}

void SessionLauncher::finishSession(QProcess* process) {
    readSessionOutput(process);
    const int row = indexOf(process);
    const bool wasConnected = row >= 0 && sessions_[row].connected;
    QString key;
    int duration = 0;
    if (wasConnected) {
        const auto& session = sessions_[row];
        key = session.skey;
        duration = static_cast<int>((QDateTime::currentMSecsSinceEpoch() - session.connectedAtMs) / 1000);
    }
    removeProcess(process, row);
    if (wasConnected)
        emit sessionEnded(key, duration);
}

void SessionLauncher::readSessionOutput(QProcess* process) {
    const int i = indexOf(process);
    if (i < 0)
        return;
    while (process->canReadLine()) {
        const QString line = QString::fromUtf8(process->readLine()).trimmed();
        if (line != QStringLiteral("@event connected") || sessions_[i].connected)
            continue;
        sessions_[i].connected = true;
        sessions_[i].connectedAtMs = QDateTime::currentMSecsSinceEpoch();
        emit sessionConnected(sessions_[i].skey);
    }
}

void SessionLauncher::removeProcess(QProcess* process, int row) {
    if (row >= 0) {
        // Never leave a usable signed ticket behind after the window ends.
        if (!sessions_[row].ownedTicketPath.isEmpty())
            QFile::remove(sessions_[row].ownedTicketPath);
        beginRemoveRows({}, row, row);
        sessions_.removeAt(row);
        endRemoveRows();
        emit countChanged();
    }
    process->deleteLater();
}

#ifdef Q_OS_WIN
void* SessionLauncher::windowForProcess(Session& s) {
    if (s.hwnd && IsWindow(static_cast<HWND>(s.hwnd)))
        return s.hwnd;
    const DWORD pid = static_cast<DWORD>(s.process->processId());
    if (pid == 0)
        return nullptr;
    struct Ctx {
        DWORD pid;
        HWND hwnd = nullptr;
    } ctx{pid};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            DWORD wpid = 0;
            GetWindowThreadProcessId(hwnd, &wpid);
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (wpid == c->pid && IsWindowVisible(hwnd) && GetWindowTextLengthW(hwnd) > 0) {
                c->hwnd = hwnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    s.hwnd = ctx.hwnd;
    return ctx.hwnd;
}
#else
void* SessionLauncher::windowForProcess(Session&) {
    return nullptr;
}
#endif
