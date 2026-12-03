#pragma once

#include <QAbstractListModel>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <algorithm>

#include "account_client.h"
#include "child_job.h"
#include "remoteflash/log.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

// Owns the session processes spawned by the control center. Each session is a
// separate remoteflash_client.exe process, so a decoder/driver crash takes
// down only that one window. The model feeds the sidebar session list; rows
// disappear when the process exits for any reason.
class SessionLauncher : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Account control plane used to refresh the ticket of sessions that were
    // launched with one. Sessions close when a refresh proves the account or
    // device is no longer authorized.
    Q_PROPERTY(AccountClient* accountClient READ accountClient WRITE setAccountClient NOTIFY accountChanged)

public:
    enum Roles { TargetRole = Qt::UserRole + 1, KeyRole };

    explicit SessionLauncher(QObject* parent = nullptr) : QAbstractListModel(parent) {}

    ~SessionLauncher() override {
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

    int rowCount(const QModelIndex& = {}) const override { return static_cast<int>(sessions_.size()); }

    AccountClient* accountClient() const { return account_; }
    void setAccountClient(AccountClient* account) {
        if (account_ == account)
            return;
        account_ = account;
        emit accountChanged();
    }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid() || index.row() >= sessions_.size())
            return {};
        const auto& s = sessions_.at(index.row());
        if (role == TargetRole)
            return s.target;
        if (role == KeyRole)
            return s.skey;
        return {};
    }

    QHash<int, QByteArray> roleNames() const override { return {{TargetRole, "target"}, {KeyRole, "skey"}}; }

    int count() const { return static_cast<int>(sessions_.size()); }

    // Spawns the session process, or raises the existing window if this target
    // is already connected. Returns true when a new process was started.
    // `refreshTicket` marks a session whose ticket this control center can
    // renew with the signed-in account. Sessions launched from a CLI-supplied
    // ticket file are not refreshed (the file may belong to another account).
    Q_INVOKABLE bool launch(const QString& target, const QString& host, int port, const QString& password,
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

    Q_INVOKABLE void raise(int index) {
        if (index < 0 || index >= sessions_.size())
            return;
#ifdef Q_OS_WIN
        HWND hwnd = windowForProcess(sessions_[index]);
        if (!hwnd)
            return;
        if (IsIconic(hwnd))
            ShowWindow(hwnd, SW_RESTORE);
        // The control center is in the foreground when the user clicks, which
        // is exactly the case Windows allows a foreground transfer for.
        SetForegroundWindow(hwnd);
#endif
    }

    Q_INVOKABLE void closeAt(int index) {
        if (index < 0 || index >= sessions_.size())
            return;
#ifdef Q_OS_WIN
        if (HWND hwnd = windowForProcess(sessions_[index])) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);  // graceful: lets the session release keys
            return;
        }
#endif
        sessions_[index].process->kill();
    }

    Q_INVOKABLE void closeAll() {
        for (int i = sessions_.size() - 1; i >= 0; --i)
            closeAt(i);
    }

signals:
    void countChanged();
    void launchFailed(QString target, QString reason);
    void sessionConnected(QString skey);
    void sessionEnded(QString skey, int durationSecs);
    void accountChanged();

private:
    struct Session {
        QProcess* process;
        QString target;
        QString skey;
        void* hwnd;
        bool connected;
        qint64 connectedAtMs;
        QString deviceId;      // non-empty when the session uses an account ticket
        QTimer* ticketTimer;
        QString ownedTicketPath;  // ticket file created here; removed on exit
    };

    // Refreshes the signed ticket before it expires and closes the window when
    // the account server refuses: a disabled account, a deleted device or a
    // signed-out control center must not keep an established session alive.
    void startTicketRefresh(QProcess* process, const QString& deviceId) {
        auto* timer = new QTimer(process);  // dies with the session process object
        timer->setTimerType(Qt::VeryCoarseTimer);
        timer->setInterval(ticketRefreshIntervalMs());
        // ticketFor() runs a nested event loop, so the process (and its row)
        // can disappear while the refresh is in flight. Track it with a
        // QPointer and re-find the row after every call.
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

    int ticketRefreshIntervalMs() const {
        // Refresh at a third of the lifetime (the server's --ticket-ttl) and at
        // least every five minutes, which also bounds how long a disabled
        // account keeps an established session. The floor keeps a tiny
        // configured TTL from spinning.
        const int ttl = account_ && account_->ticketTtlSecs() > 0 ? account_->ticketTtlSecs() : 3600;
        return std::clamp(ttl / 3, 15, 300) * 1000;
    }

    int indexOf(QProcess* process) const {
        for (int i = 0; i < sessions_.size(); ++i)
            if (sessions_[i].process == process)
                return i;
        return -1;
    }

    void finishSession(QProcess* process) {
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

    void readSessionOutput(QProcess* process) {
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

    void removeProcess(QProcess* process, int row) {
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
    HWND windowForProcess(Session& s) {
        if (s.hwnd && IsWindow(static_cast<HWND>(s.hwnd)))
            return static_cast<HWND>(s.hwnd);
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
    void* windowForProcess(Session&) { return nullptr; }
#endif

    QList<Session> sessions_;
    QPointer<AccountClient> account_;
};
