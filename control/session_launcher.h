#pragma once

#include <QAbstractListModel>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QProcess>
#include <QtQml/qqmlregistration.h>

#include <algorithm>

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

public:
    enum Roles { TargetRole = Qt::UserRole + 1, KeyRole };

    explicit SessionLauncher(QObject* parent = nullptr) : QAbstractListModel(parent) {}

    ~SessionLauncher() override {
        // Detach the removal handlers first: a process exiting during teardown
        // would otherwise fire finished(), which mutates sessions_ out from
        // under the loops below.
        for (auto& s : sessions_)
            s.process->disconnect(this);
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

    QHash<int, QByteArray> roleNames() const override {
        return {{TargetRole, "target"}, {KeyRole, "skey"}};
    }

    int count() const { return static_cast<int>(sessions_.size()); }

    // Spawns the session process, or raises the existing window if this target
    // is already connected. Returns true when a new process was started.
    Q_INVOKABLE bool launch(const QString& target, const QString& host, int port, const QString& password,
                            const QString& relay, const QString& deviceId, bool forceRelay) {
        const QString skey = (!deviceId.isEmpty() ? QStringLiteral("id:") : QStringLiteral("ip:")) + target;
        for (int i = 0; i < sessions_.size(); ++i) {
            if (sessions_[i].skey == skey) {
                raise(i);
                return false;
            }
        }

        QStringList args{QStringLiteral("--password-stdin"),
                         QStringLiteral("--port"), QString::number(port)};
        if (!deviceId.isEmpty())
            args << QStringLiteral("--id") << deviceId;
        else
            args << QStringLiteral("--host") << host;
        if (!relay.isEmpty())
            args << QStringLiteral("--relay") << relay;
        if (forceRelay)
            args << QStringLiteral("--force-relay");

        // remoteflash_client.exe is the pure session process; it sits next to remoteflash.
        auto* process = new QProcess(this);
        process->setProgram(QCoreApplication::applicationDirPath() + QStringLiteral("/remoteflash_client.exe"));
        process->setArguments(args);
        process->setProcessChannelMode(QProcess::MergedChannels);

        const int row = static_cast<int>(sessions_.size());
        beginInsertRows({}, row, row);
        sessions_.append({process, target, skey, nullptr, false, 0});
        endInsertRows();
        emit countChanged();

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
            const QString target = targetFor(process);
            const QString reason = process->errorString();
            removeProcess(process);
            emit launchFailed(target, reason);
        });
        connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, process](int, QProcess::ExitStatus) {
                    readSessionOutput(process);
                    const int duration = finishDuration(process);
                    const QString key = keyFor(process);
                    const bool wasConnected = connectedFor(process);
                    removeProcess(process);
                    if (wasConnected)
                        emit sessionEnded(key, duration);
                });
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

private:
    struct Session {
        QProcess* process;
        QString target;
        QString skey;
        void* hwnd;
        bool connected;
        qint64 connectedAtMs;
    };

    int indexOf(QProcess* process) const {
        for (int i = 0; i < sessions_.size(); ++i)
            if (sessions_[i].process == process)
                return i;
        return -1;
    }

    QString targetFor(QProcess* process) const {
        const int i = indexOf(process);
        return i >= 0 ? sessions_[i].target : QString();
    }

    QString keyFor(QProcess* process) const {
        const int i = indexOf(process);
        return i >= 0 ? sessions_[i].skey : QString();
    }

    bool connectedFor(QProcess* process) const {
        const int i = indexOf(process);
        return i >= 0 && sessions_[i].connected;
    }

    int finishDuration(QProcess* process) const {
        const int i = indexOf(process);
        if (i < 0 || !sessions_[i].connected)
            return 0;
        return static_cast<int>((QDateTime::currentMSecsSinceEpoch() - sessions_[i].connectedAtMs) / 1000);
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

    void removeProcess(QProcess* process) {
        for (int i = 0; i < sessions_.size(); ++i) {
            if (sessions_[i].process == process) {
                beginRemoveRows({}, i, i);
                sessions_.removeAt(i);
                endRemoveRows();
                emit countChanged();
                break;
            }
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
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            DWORD wpid = 0;
            GetWindowThreadProcessId(hwnd, &wpid);
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (wpid == c->pid && IsWindowVisible(hwnd) && GetWindowTextLengthW(hwnd) > 0) {
                c->hwnd = hwnd;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
        s.hwnd = ctx.hwnd;
        return ctx.hwnd;
    }
#else
    void* windowForProcess(Session&) { return nullptr; }
#endif

    QList<Session> sessions_;
};
