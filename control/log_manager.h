#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

// QML-facing handle for the on-disk log files: where they are, opening the
// folder in Explorer, and wiping them on user request. The files themselves
// are written by the core logging module; this type only exposes it.
class LogManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString logDir READ logDir CONSTANT)

public:
    explicit LogManager(QObject* parent = nullptr);

    QString logDir() const;

    Q_INVOKABLE void openLogDir();

    // Returns the number of files that could not be deleted because a running
    // process still holds them open; zero means a clean sweep.
    Q_INVOKABLE int clearLogs();
};
