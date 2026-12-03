#include "log_manager.h"

#include <QDesktopServices>
#include <QDir>
#include <QUrl>

#include "remoteflash/log.h"

LogManager::LogManager(QObject* parent) : QObject(parent) {}

QString LogManager::logDir() const {
    return QDir::toNativeSeparators(QString::fromStdWString(remoteflash::log::dir().wstring()));
}

void LogManager::openLogDir() {
    QDesktopServices::openUrl(QUrl::fromLocalFile(logDir()));
}

int LogManager::clearLogs() {
    return remoteflash::log::clearAll();
}
