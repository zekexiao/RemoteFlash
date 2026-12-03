#pragma once

#include <QAbstractListModel>
#include <QList>
#include <QStringList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

// Device-centric replacement for the flat connection history. A device is a
// remote machine the user connects to: target (device ID or IP), an editable
// display name, the saved password, one group and a free-form note. Every
// connect appends a timestamp to the device's connection list; session end
// fills in the matching duration when the session process reports it.
//
// Connecting to a target records that connection (keyed by target+isId) but
// does not make it a managed device: only an explicit "add device" or the
// recent list's add action sets the managed flag. The devices page lists
// managed devices only, so ad-hoc connections do not pile up as ungrouped
// entries; the archive still keeps their history for the recent list.
// Everything persists as one JSON document under %APPDATA%/remoteflash.
class DeviceModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int managedCount READ managedCount NOTIFY countChanged)
    Q_PROPERTY(QStringList groups READ groups NOTIFY groupsChanged)
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    struct Device {
        QString key;
        QString name;
        QString target;
        bool isId = false;
        QString password;
        QString group;
        QString note;
        bool managed = false;       // explicitly added to device management
        QList<qint64> connections;  // most recent first
        QList<int> durations;       // seconds, aligned with connections; 0 unknown
    };

    enum Roles {
        KeyRole = Qt::UserRole + 1,
        NameRole,          // display name (formatted): user name, or ID, or IP
        RawNameRole,       // the user-given name as typed, possibly empty
        TargetRole,
        IsIdRole,
        PasswordRole,
        GroupRole,
        NoteRole,
        TimeRole,          // formatted last-connect time, HistoryModel-compatible
        ConnectCountRole,
        TimesRole,         // formatted timestamps, most recent first
        ManagedRole,       // listed on the devices page
    };

    explicit DeviceModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    int revision() const { return revision_; }

    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const;
    int managedCount() const;

    // Role snapshot for QML filter helpers (the devices page needs to test
    // rows other than the delegate's own when deciding where dividers go).
    Q_INVOKABLE QVariantMap device(int row) const;

    // Display rule agreed in the design review: a user-named device shows its
    // name; unnamed shows the device ID (grouped 3-3-3) if it has one,
    // otherwise the bare IP/address.
    static QString displayName(const Device& d);
    static QString formatTime(qint64 ts);

    // ---- connect path: auto-register + timestamp ----
    Q_INVOKABLE void touch(const QString& target, const QString& password, bool isId);

    Q_INVOKABLE void addDevice(const QString& name, const QString& target, bool isId, const QString& password,
                               const QString& group, const QString& note);

    // Promote a recent connection to device management without touching the
    // name/group/note the user may already have set.
    Q_INVOKABLE void manage(const QString& target, bool isId);

    Q_INVOKABLE void updateDevice(const QString& key, const QString& name, const QString& password,
                                  const QString& group, const QString& note);
    Q_INVOKABLE void removeDevice(const QString& key);
    Q_INVOKABLE void recordDuration(const QString& key, int secs);

    // ---- groups ----
    QStringList groups() const { return groups_; }

    Q_INVOKABLE void addGroup(const QString& name);
    Q_INVOKABLE void renameGroup(const QString& from, const QString& to);
    // Devices in a deleted group fall back to ungrouped.
    Q_INVOKABLE void removeGroup(const QString& name);
    Q_INVOKABLE int groupCount(const QString& group) const;
    Q_INVOKABLE int ungroupedCount() const;

signals:
    void countChanged();
    void groupsChanged();
    void revisionChanged();

private:
    // QML bindings calling invokables (groupCount etc.) only re-evaluate
    // when a referenced property changes - bump this on every mutation.
    void bump();
    static QString makeKey(const QString& target, bool isId);
    QString storagePath() const;
    void save();
    void load();

    int revision_ = 0;
    QList<Device> devices_;  // most recently connected first
    QStringList groups_;
};
