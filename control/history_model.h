#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QStandardPaths>
#include <QtQml/qqmlregistration.h>

// One entry per successful connect attempt, most recent first, persisted as
// JSON under %APPDATA%/remoteflash. Reconnecting the same target moves it to the
// top instead of duplicating it.
class HistoryModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Roles { TargetRole = Qt::UserRole + 1, PasswordRole, IsIdRole, TimeRole };

    explicit HistoryModel(QObject* parent = nullptr) : QAbstractListModel(parent) { load(); }

    int rowCount(const QModelIndex& = {}) const override { return static_cast<int>(entries_.size()); }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid() || index.row() >= entries_.size())
            return {};
        const auto& e = entries_.at(index.row());
        switch (role) {
        case TargetRole: return e.target;
        case PasswordRole: return e.password;
        case IsIdRole: return e.isId;
        case TimeRole: return QDateTime::fromMSecsSinceEpoch(e.timestamp).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        }
        return {};
    }

    QHash<int, QByteArray> roleNames() const override {
        return {{TargetRole, "target"}, {PasswordRole, "password"}, {IsIdRole, "isId"}, {TimeRole, "time"}};
    }

    int count() const { return static_cast<int>(entries_.size()); }

    Q_INVOKABLE void add(const QString& target, const QString& password, bool isId) {
        for (int i = 0; i < entries_.size(); ++i) {
            if (entries_[i].target == target && entries_[i].isId == isId) {
                beginRemoveRows({}, i, i);
                entries_.removeAt(i);
                endRemoveRows();
                break;
            }
        }
        beginInsertRows({}, 0, 0);
        entries_.prepend({target, password, isId, QDateTime::currentMSecsSinceEpoch()});
        while (entries_.size() > 50)
            entries_.removeLast();
        endInsertRows();
        emit countChanged();
        save();
    }

    Q_INVOKABLE void removeAt(int row) {
        if (row < 0 || row >= entries_.size())
            return;
        beginRemoveRows({}, row, row);
        entries_.removeAt(row);
        endRemoveRows();
        emit countChanged();
        save();
    }

    Q_INVOKABLE void clearAll() {
        if (entries_.isEmpty())
            return;
        beginResetModel();
        entries_.clear();
        endResetModel();
        emit countChanged();
        save();
    }

signals:
    void countChanged();

private:
    struct Entry {
        QString target;
        QString password;
        bool isId = false;
        qint64 timestamp = 0;
    };

    static QString storagePath() {
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/history.json");
    }

    void load() {
        QFile f(storagePath());
        if (!f.open(QIODevice::ReadOnly))
            return;
        const auto doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isArray())
            return;
        for (const auto& v : doc.array()) {
            const auto o = v.toObject();
            const QString target = o.value(QStringLiteral("target")).toString();
            if (target.isEmpty())
                continue;
            entries_.append({target, o.value(QStringLiteral("password")).toString().isEmpty()
                                           ? o.value(QStringLiteral("pin")).toString()
                                           : o.value(QStringLiteral("password")).toString(),
                             o.value(QStringLiteral("isId")).toBool(),
                             static_cast<qint64>(o.value(QStringLiteral("ts")).toDouble())});
            if (entries_.size() >= 50)
                break;
        }
    }

    void save() const {
        QJsonArray arr;
        for (const auto& e : entries_) {
            QJsonObject o;
            o.insert(QStringLiteral("target"), e.target);
            o.insert(QStringLiteral("password"), e.password);
            o.insert(QStringLiteral("isId"), e.isId);
            o.insert(QStringLiteral("ts"), static_cast<double>(e.timestamp));
            arr.append(o);
        }
        QFile f(storagePath());
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    }

    QList<Entry> entries_;
};
