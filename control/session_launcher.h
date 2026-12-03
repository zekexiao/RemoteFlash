#pragma once

#include <QAbstractListModel>
#include <QPointer>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include "account_client.h"

class QProcess;
class QTimer;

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

    explicit SessionLauncher(QObject* parent = nullptr);
    ~SessionLauncher() override;

    int rowCount(const QModelIndex& parent = {}) const override;

    AccountClient* accountClient() const { return account_; }
    void setAccountClient(AccountClient* account);

    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int count() const { return static_cast<int>(sessions_.size()); }

    // Spawns the session process, or raises the existing window if this target
    // is already connected. Returns true when a new process was started.
    // `refreshTicket` marks a session whose ticket this control center can
    // renew with the signed-in account. Sessions launched from a CLI-supplied
    // ticket file are not refreshed (the file may belong to another account).
    Q_INVOKABLE bool launch(const QString& target, const QString& host, int port, const QString& password,
                            const QString& relay, const QString& relayKey, const QString& accountTicket,
                            const QString& deviceId, bool forceRelay, bool refreshTicket);

    Q_INVOKABLE void raise(int index);
    Q_INVOKABLE void closeAt(int index);
    Q_INVOKABLE void closeAll();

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
    void startTicketRefresh(QProcess* process, const QString& deviceId);
    int ticketRefreshIntervalMs() const;
    int indexOf(QProcess* process) const;
    void finishSession(QProcess* process);
    void readSessionOutput(QProcess* process);
    void removeProcess(QProcess* process, int row);
    // Returns the native window handle as void* to keep windows.h out of the
    // header; callers cast to HWND under Q_OS_WIN.
    void* windowForProcess(Session& session);

    QList<Session> sessions_;
    QPointer<AccountClient> account_;
};
