#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QtQml/qqmlregistration.h>

#include "secret_store.h"

// Device-centric replacement for the flat connection history. A device is a
// remote machine the user connects to: target (device ID or IP), an editable
// display name, the saved password, one group and a free-form note. Every
// connect appends a timestamp to the device's connection list; session end
// fills in the matching duration when the session process reports it.
//
// Connecting to a target auto-registers it (keyed by target+isId), so the
// archive builds itself; the devices page only adds management dimensions.
// Everything persists as one JSON document under %APPDATA%/remoteflash.
class DeviceModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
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
    };

    explicit DeviceModel(QObject* parent = nullptr) : QAbstractListModel(parent) { load(); }

    int rowCount(const QModelIndex& = {}) const override { return static_cast<int>(devices_.size()); }

    int revision() const { return revision_; }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid() || index.row() >= devices_.size())
            return {};
        const auto& d = devices_.at(index.row());
        switch (role) {
        case KeyRole: return d.key;
        case NameRole: return displayName(d);
        case RawNameRole: return d.name;
        case TargetRole: return d.target;
        case IsIdRole: return d.isId;
        case PasswordRole: return d.password;
        case GroupRole: return d.group;
        case NoteRole: return d.note;
        case TimeRole: return d.connections.isEmpty() ? QString() : formatTime(d.connections.first());
        case ConnectCountRole: return static_cast<int>(d.connections.size());
        case TimesRole: {
            QStringList out;
            for (int i = 0; i < d.connections.size(); ++i) {
                QString text = formatTime(d.connections[i]);
                const int secs = i < d.durations.size() ? d.durations[i] : 0;
                if (secs >= 60)
                    text += QStringLiteral(" · %1 分钟").arg(secs / 60);
                else if (secs > 0)
                    text += QStringLiteral(" · 不到 1 分钟");
                out << text;
            }
            return out;
        }
        }
        return {};
    }

    QHash<int, QByteArray> roleNames() const override {
        return {{KeyRole, "key"},         {NameRole, "name"},
                {RawNameRole, "rawName"}, {TargetRole, "target"},
                {IsIdRole, "isId"},       {PasswordRole, "password"},
                {GroupRole, "group"},     {NoteRole, "note"},
                {TimeRole, "time"},       {ConnectCountRole, "connectCount"},
                {TimesRole, "times"}};
    }

    int count() const { return static_cast<int>(devices_.size()); }

    // Display rule agreed in the design review: a user-named device shows its
    // name; unnamed shows the device ID (grouped 3-3-3) if it has one,
    // otherwise the bare IP/address.
    static QString displayName(const Device& d) {
        if (!d.name.isEmpty())
            return d.name;
        if (d.isId && d.target.size() == 9)
            return d.target.left(3) + u" " + d.target.mid(3, 3) + u" " + d.target.right(3);
        return d.target;
    }

    static QString formatTime(qint64 ts) {
        const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ts);
        const QDate today = QDate::currentDate();
        if (dt.date() == today)
            return QStringLiteral("今天 ") + dt.toString(QStringLiteral("HH:mm"));
        if (dt.date() == today.addDays(-1))
            return QStringLiteral("昨天 ") + dt.toString(QStringLiteral("HH:mm"));
        return dt.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    }

    // ---- connect path: auto-register + timestamp ----
    Q_INVOKABLE void touch(const QString& target, const QString& password, bool isId) {
        const QString key = makeKey(target, isId);
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].key == key) {
                devices_[i].connections.prepend(QDateTime::currentMSecsSinceEpoch());
                devices_[i].durations.prepend(0);
                while (devices_[i].connections.size() > 50) {
                    devices_[i].connections.removeLast();
                    if (devices_[i].durations.size() > devices_[i].connections.size())
                        devices_[i].durations.removeLast();
                }
                if (!password.isEmpty())
                    devices_[i].password = password;
                // Most-recent-first ordering: move to the top.
                if (i != 0) {
                    beginMoveRows({}, i, i, {}, 0);
                    devices_.move(i, 0);
                    endMoveRows();
                } else {
                    emit dataChanged(index(0), index(0));
                }
                save();
                bump();
                emit countChanged();
                bump();
                return;
            }
        }
        Device d;
        d.key = key;
        d.target = target;
        d.isId = isId;
        d.password = password;
        d.connections.prepend(QDateTime::currentMSecsSinceEpoch());
        d.durations.prepend(0);
        beginInsertRows({}, 0, 0);
        devices_.prepend(d);
        endInsertRows();
        save();
        bump();
        emit countChanged();
    }

    Q_INVOKABLE void addDevice(const QString& name, const QString& target, bool isId, const QString& password,
                               const QString& group, const QString& note) {
        const QString key = makeKey(target, isId);
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].key == key) {
                updateDevice(key, name, password, group, note);
                return;
            }
        }
        Device d;
        d.key = key;
        d.name = name;
        d.target = target;
        d.isId = isId;
        d.password = password;
        d.group = group;
        d.note = note;
        beginInsertRows({}, 0, 0);
        devices_.prepend(d);
        endInsertRows();
        save();
        bump();
        emit countChanged();
    }

    Q_INVOKABLE void updateDevice(const QString& key, const QString& name, const QString& password,
                                  const QString& group, const QString& note) {
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].key == key) {
                devices_[i].name = name;
                devices_[i].password = password;
                devices_[i].group = group;
                devices_[i].note = note;
                emit dataChanged(index(i), index(i));
                save();
                bump();
                return;
            }
        }
    }

    Q_INVOKABLE void removeDevice(const QString& key) {
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].key == key) {
                beginRemoveRows({}, i, i);
                devices_.removeAt(i);
                endRemoveRows();
                save();
                bump();
                emit countChanged();
                bump();
                return;
            }
        }
    }

    Q_INVOKABLE void recordDuration(const QString& key, int secs) {
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].key != key)
                continue;
            while (devices_[i].durations.size() < devices_[i].connections.size())
                devices_[i].durations.append(0);
            if (!devices_[i].durations.isEmpty()) {
                devices_[i].durations[0] = secs;
                emit dataChanged(index(i), index(i));
                save();
                bump();
            }
            return;
        }
    }

    // ---- groups ----
    QStringList groups() const { return groups_; }

    Q_INVOKABLE void addGroup(const QString& name) {
        const QString trimmed = name.trimmed();
        if (trimmed.isEmpty() || groups_.contains(trimmed))
            return;
        groups_.append(trimmed);
        groups_.sort();
        save();
        bump();
        emit groupsChanged();
    }

    Q_INVOKABLE void renameGroup(const QString& from, const QString& to) {
        const QString trimmed = to.trimmed();
        const int gi = groups_.indexOf(from);
        if (gi < 0 || trimmed.isEmpty() || groups_.contains(trimmed))
            return;
        groups_[gi] = trimmed;
        groups_.sort();
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].group == from) {
                devices_[i].group = trimmed;
                emit dataChanged(index(i), index(i));
            }
        }
        save();
        bump();
        emit groupsChanged();
    }

    // Devices in a deleted group fall back to ungrouped.
    Q_INVOKABLE void removeGroup(const QString& name) {
        if (!groups_.removeOne(name))
            return;
        for (int i = 0; i < devices_.size(); ++i) {
            if (devices_[i].group == name) {
                devices_[i].group.clear();
                emit dataChanged(index(i), index(i));
            }
        }
        save();
        bump();
        emit groupsChanged();
    }

    Q_INVOKABLE int groupCount(const QString& group) const {
        int n = 0;
        for (const auto& d : devices_) {
            if (d.group == group)
                ++n;
        }
        return n;
    }

    Q_INVOKABLE int ungroupedCount() const {
        int n = 0;
        for (const auto& d : devices_) {
            if (d.group.isEmpty() || !groups_.contains(d.group))
                ++n;
        }
        return n;
    }

signals:
    void countChanged();
    void groupsChanged();
    void revisionChanged();

private:
    // QML bindings calling invokables (groupCount etc.) only re-evaluate
    // when a referenced property changes - bump this on every mutation.
    void bump() {
        ++revision_;
        emit revisionChanged();
    }

private:
    static QString makeKey(const QString& target, bool isId) {
        return (isId ? QStringLiteral("id:") : QStringLiteral("ip:")) + target;
    }

    QString storagePath() const {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        return dir + QStringLiteral("/devices.json");
    }

    void save() {
        QJsonArray arr;
        for (const auto& d : devices_) {
            QJsonObject o;
            o[QStringLiteral("name")] = d.name;
            o[QStringLiteral("target")] = d.target;
            o[QStringLiteral("isId")] = d.isId;
            o[QStringLiteral("password")] = remoteflash::secret::protect(d.password);
            o[QStringLiteral("group")] = d.group;
            o[QStringLiteral("note")] = d.note;
            QJsonArray times;
            for (qint64 ts : d.connections)
                times.append(static_cast<double>(ts));
            o[QStringLiteral("connections")] = times;
            QJsonArray durationValues;
            for (int duration : d.durations)
                durationValues.append(duration);
            o[QStringLiteral("durations")] = durationValues;
            arr.append(o);
        }
        QJsonObject root;
        root[QStringLiteral("devices")] = arr;
        root[QStringLiteral("groups")] = QJsonArray::fromStringList(groups_);
        // QStandardPaths only computes the location; nothing creates the
        // directory, and QFile::open fails silently without it.
        const QString path = storagePath();
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    }

    void load() {
        QFile f(storagePath());
        if (!f.open(QIODevice::ReadOnly))
            return;
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        for (const auto& v : root[QStringLiteral("groups")].toArray())
            groups_.append(v.toString());
        for (const auto& v : root[QStringLiteral("devices")].toArray()) {
            const QJsonObject o = v.toObject();
            Device d;
            d.name = o[QStringLiteral("name")].toString();
            d.target = o[QStringLiteral("target")].toString();
            d.isId = o[QStringLiteral("isId")].toBool();
            d.password = remoteflash::secret::unprotect(o[QStringLiteral("password")].toString());
            d.group = o[QStringLiteral("group")].toString();
            d.note = o[QStringLiteral("note")].toString();
            for (const auto& tv : o[QStringLiteral("connections")].toArray())
                d.connections.append(static_cast<qint64>(tv.toDouble()));
            for (const auto& dv : o[QStringLiteral("durations")].toArray())
                d.durations.append(dv.toInt());
            while (d.durations.size() < d.connections.size())
                d.durations.append(0);
            while (d.durations.size() > d.connections.size())
                d.durations.removeLast();
            d.key = makeKey(d.target, d.isId);
            if (!d.target.isEmpty())
                devices_.append(d);
        }
    }

    int revision_ = 0;
    QList<Device> devices_;   // most recently connected first
    QStringList groups_;
};
